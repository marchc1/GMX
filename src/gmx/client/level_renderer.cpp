#include "gmx/client/level_renderer.h"

#include "gmx/client/game_files.h"
#include "gmx/client/static_props.h"
#include "gmx/client/sun_shadows.h"
#include "gmx/client/world_shader.h"
#include "gmx/engine/client_view_patch.h"
#include "gmx/engine/double_queries.h"
#include "gmx/level/level.h"
#include "gmx/level/level_light.h"
#include "gmx/level/level_trace.h"
#include "gmx/log.h"
#include "gmx/memory/code.h"
#include "gmx/platform/module.h"
#include "gmx/platform/process.h"
#include "gmx/world/generator.h"
#include "gmx/world/keyvalue_text.h"
#include "gmx/world/model_lighting.h"
#include "gmx/world/sky_light.h"
#include "gmx/world/studio_model.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <numbers>
#include <numeric>
#include <optional>
#include <thread>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <windows.h>

namespace gmx::client
{
	namespace
	{
		// Slots in 2026.09.17

		// IMaterialSystem
		constexpr const char* MaterialSystemVersion = "VMaterialSystem080";
		constexpr int CreateMaterialSlot = 70;
		constexpr int FindMaterialSlot = 71;
		constexpr int GetRenderContextSlot = 98;
		/// CreateNamedTextureFromBitsEx(name, group, width, height, mips, format, size, bits, flags), which copies the bits
		constexpr int CreateTextureFromBitsSlot = 127;
		// IMaterialSystemHardwareConfig
		constexpr const char* HardwareConfigVersion = "MaterialSystemHardwareConfig012";
		constexpr int GetHdrTypeSlot = 54;
		// IMatRenderContext, which GMod builds without IRefCounted
		constexpr int BeginRenderSlot = 0;
		constexpr int EndRenderSlot = 1;
		constexpr int BindSlot = 7;
		constexpr int MatrixModeSlot = 18;
		constexpr int PushMatrixSlot = 19;
		constexpr int PopMatrixSlot = 20;
		constexpr int TranslateSlot = 34;
		constexpr int CreateStaticMeshSlot = 52;
		constexpr int DestroyStaticMeshSlot = 53;
		/// Binds the texture as lightmap page -3, the user's
		constexpr int BindLightmapTextureSlot = 108;
		constexpr int SetIntParameterSlot = 113;
		// IMesh
		constexpr int DrawSlot = 13;
		constexpr int LockMeshSlot = 18;
		constexpr int UnlockMeshSlot = 21;
		// IMaterial
		constexpr int MappingWidthSlot = 4;
		constexpr int MappingHeightSlot = 5;
		constexpr int FindVarSlot = 11;
		constexpr int MaterialAddRefSlot = 12;
		constexpr int MaterialReleaseSlot = 13;
		constexpr int RecomputeSnapshotsSlot = 16;
		constexpr int IsTranslucentSlot = 17;
		constexpr int VertexFormatSlot = 20;
		constexpr int HasProxySlot = 21;
		constexpr int SetVarFlagSlot = 29;
		constexpr int GetVarFlagSlot = 30;
		/// MATERIAL_VAR_DECAL
		constexpr int DecalFlag = 1 << 16;
		constexpr int ShaderParamCountSlot = 40;
		constexpr int ShaderParamsSlot = 41;
		constexpr int ShaderNameSlot = 49;
		// IMaterialVar
		constexpr int VarNameSlot = 1;
		constexpr int VarStringSlot = 6;
		constexpr int VarIsDefinedSlot = 17;
		constexpr int VarCopyFromSlot = 22;
		// ITexture
		constexpr int TextureAddRefSlot = 10;
		constexpr int TextureReleaseSlot = 11;

		constexpr int MaterialModel = 10;
		/// VERTEX_FORMAT_COMPRESSED, which WorldStaticMeshCreate clears
		constexpr std::uint64_t CompressedVertices = 0x400;
		constexpr std::uint64_t VertexPosition = 0x1;
		/// DRAWWORLDLISTS_DRAW_SHADOWDEPTH and DRAWWORLDLISTS_DRAW_REFLECTION
		constexpr unsigned long ShadowDepthPass = 0x40;
		constexpr unsigned long ReflectionPass = 0x100;
		/// DRAWWORLDLISTS_DRAW_WATERSURFACE and DRAWWORLDLISTS_DRAW_REFRACTION
		constexpr unsigned long WaterSurfacePass = 0x8;
		constexpr unsigned long RefractionPass = 0x80;
		// ImageFormat
		constexpr int Rgba8888 = 0;
		constexpr int Rgba16161616F = 24;
		constexpr int Rgba16161616 = 25;
		// TEXTUREFLAGS: clamped, no mips or LOD, and sRGB for LDR as the engine's own pages
		constexpr int TextureFlags = 0x4 | 0x8 | 0x100 | 0x200;
		constexpr int SrgbFlag = 0x40;

		// MeshDesc_t: per attribute a stride, then pointers; IndexDesc_t after
		constexpr std::ptrdiff_t DescPositionSize = 0x00;
		constexpr std::ptrdiff_t DescNormalSize = 0x0c;
		constexpr std::ptrdiff_t DescColorSize = 0x10;
		constexpr std::ptrdiff_t DescSpecularSize = 0x14;
		constexpr std::ptrdiff_t DescTexCoordSize = 0x18;
		constexpr std::ptrdiff_t DescTangentSSize = 0x38;
		constexpr std::ptrdiff_t DescTangentTSize = 0x3c;
		constexpr std::ptrdiff_t DescPosition = 0x58;
		constexpr std::ptrdiff_t DescNormal = 0x70;
		constexpr std::ptrdiff_t DescColor = 0x78;
		constexpr std::ptrdiff_t DescSpecular = 0x80;
		constexpr std::ptrdiff_t DescTexCoord = 0x88;
		constexpr std::ptrdiff_t DescTangentS = 0xc8;
		constexpr std::ptrdiff_t DescTangentT = 0xd0;
		constexpr std::ptrdiff_t DescFirstVertex = 0xe8;
		constexpr std::ptrdiff_t DescIndices = 0xf0;
		constexpr std::ptrdiff_t DescIndexSize = 0x100;
		constexpr std::size_t DescSize = 0x108;

		/// The tiles' meshes' page: a luxel per surface direction
		constexpr int DirectionPageSize = 256;
		/// The columns' pages, a block of luxels per column
		constexpr int GroundPageSize = 2048;

		constexpr const char* StockShadersOption = "-gmx_stock_shaders";

		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return reinterpret_cast<Fn>((*static_cast<void***>(object))[slot]);
		}

		template <class T>
		T Get(const std::byte* base, std::ptrdiff_t offset)
		{
			T value;
			std::memcpy(&value, base + offset, sizeof(T));
			return value;
		}

		void* Interface(const char* module, const char* version)
		{
			using CreateInterfaceFn = void* (*)(const char* name, int* code);
			auto* handle = GetModuleHandleA(module);
			auto create = handle ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(handle, "CreateInterface")) : nullptr;
			return create ? create(version, nullptr) : nullptr;
		}

		/// BeginRender and EndRender around what's done with it
		class RenderContext
		{
		public:
			explicit RenderContext(void* materials)
				: context_(Virtual<void* (*)(void*)>(materials, GetRenderContextSlot)(materials))
			{
				if (context_)
					Virtual<void (*)(void*)>(context_, BeginRenderSlot)(context_);
			}
			~RenderContext()
			{
				if (context_)
					Virtual<void (*)(void*)>(context_, EndRenderSlot)(context_);
			}
			RenderContext(const RenderContext&) = delete;
			RenderContext& operator=(const RenderContext&) = delete;

			void* operator*() const { return context_; }
			explicit operator bool() const { return context_ != nullptr; }

		private:
			void* context_;
		};

		struct Vertex
		{
			math::Vector3f position;
			math::Vector3f normal;
			math::Vector3f tangentS;
			math::Vector3f tangentT;
			/// In texels: divided by the material's mapping size when drawn
			float base[2] = {};
			float lightmap[2] = {};
			std::uint32_t color = 0xffffffff;
			/// The engine's vertex specular: a four-way blend material's weights
			std::uint32_t specular = 0;
		};

		/// Linear light
		struct Page
		{
			int width = 0;
			int height = 0;
			std::vector<math::Vector3f> texels;
		};

		struct Drawn
		{
			void* mesh = nullptr;
			void* material = nullptr;
			std::size_t page = 0;
			bool translucent = false;
			math::Vector3d corner;
			/// In the world
			partition::Bounds bounds;
		};

		struct WaterMesh
		{
			void* mesh = nullptr;
			void* material = nullptr;
			double surface = 0.0;
			/// Seen from under the surface, with the sea's underside material
			bool underside = false;
		};

		/// A node of the heightfield's quadtree: at level L it covers 2^L columns a side, reading every 2^L-th sample, with as
		/// many cells as a column
		struct GroundNode
		{
			int level = 0;
			std::int32_t x = 0;
			std::int32_t y = 0;
			/// In the world
			partition::Bounds bounds;
			/// MATERIALS: its first column's
			std::uint32_t material = 0;
			std::array<std::int32_t, 4> children{-1, -1, -1, -1};
			/// Its light block's place on a page, and the world units between its texels
			std::size_t lightPage = 0;
			double lightX = 0.0;
			double lightY = 0.0;
			double lightSpacing = 1.0;
			void* mesh = nullptr;
			void* drawnMaterial = nullptr;
			/// The surfaces of the seas its ground dips under, made and let go with its mesh
			std::vector<WaterMesh> waters;
			/// Its mesh is never let go
			bool kept = false;
			/// The frames it was last drawn and last asked for
			std::uint64_t used = 0;
			std::uint64_t wanted = 0;
		};

		struct Ground
		{
			std::vector<GroundNode> nodes;
			std::vector<std::int32_t> roots;
			/// Nodes asked for this frame, without meshes
			std::vector<std::int32_t> requests;
			/// Nodes drawn in this view with water over them
			std::vector<std::int32_t> watered;
			std::uint64_t frame = 0;
			int meshes = 0;
		};

		struct Graphics
		{
			std::vector<void*> pages;
			std::vector<std::pair<int, int>> pageSizes;
			std::vector<Drawn> drawn;
			std::vector<PropPlacement> props;
			std::vector<partition::Bounds> propBounds;
			Ground ground;
		};

		/// ConVar::SetValue(int)
		using SetIntValueFn = void (*)(void* convar, int value);

		struct State
		{
			/// mat_fullbright and its SetValue(int), as the engine sets it for an unlit level
			void* fullbright = nullptr;
			SetIntValueFn setFullbright = nullptr;
			/// The level's world hasn't been drawn yet
			bool firstDraw = false;
			void* materials = nullptr;
			void* hardware = nullptr;
			bool worldShader = true;
			/// By name: its GMX_World copy, or null where the material is drawn as it is
			std::map<std::string, void*, std::less<>> worldMaterials;
			std::shared_ptr<const level::Level> level;
			std::unique_ptr<Graphics> graphics;
			int uploads = 0;
			/// The level's, as it was lit
			std::optional<world::SkyLight> sky;
			/// Its lamps as the engine would load them from vrad's world lights
			std::vector<world::ModelLight> worldLights;
			/// The light bounced onto models, as it was lit
			std::shared_ptr<const level::BounceProbes> bounce;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		int HdrType(const State& state)
		{
			return state.hardware ? Virtual<int (*)(void*)>(state.hardware, GetHdrTypeSlot)(state.hardware) : 0;
		}

		std::uint16_t Half(float value)
		{
			auto bits = std::bit_cast<std::uint32_t>(value);
			std::uint32_t sign = (bits >> 16) & 0x8000;
			int exponent = static_cast<int>((bits >> 23) & 0xff) - 127 + 15;
			std::uint32_t mantissa = bits & 0x7fffff;
			if (exponent <= 0)
				return static_cast<std::uint16_t>(sign);
			if (exponent >= 31)
				return static_cast<std::uint16_t>(sign | 0x7bff);
			return static_cast<std::uint16_t>(sign | (exponent << 10) | (mantissa >> 13));
		}

		/// lineartovertex as a lightmap byte: linear light to gamma 2.2, halved for overbright 2, at most 1 (BuildGammaTable).
		/// A table of the engine's 4096 steps
		std::byte LinearToLightmapByte(double linear)
		{
			static const auto table = [] {
				std::array<std::byte, 4096> bytes{};
				for (int index = 0; index < 4096; ++index)
				{
					float value = std::min(std::pow(index / 1024.0f, 1.0f / 2.2f) * 0.5f, 1.0f);
					bytes[static_cast<std::size_t>(index)] = static_cast<std::byte>(std::clamp(static_cast<int>(std::lround(value * 255.0f)), 0, 255));
				}
				return bytes;
			}();
			double scaled = linear * 1024.0;
			auto index = scaled > 0.0 ? static_cast<std::size_t>(std::min(scaled, 4095.0) + 0.5) : std::size_t{0};
			return table[index];
		}

		/// The page as the engine fills its own: LDR through lineartolightmap, HDR integer scaled by 1/16, HDR float as it is
		std::vector<std::byte> PageBits(const Page& page, int hdrType, int& format)
		{
			std::vector<std::byte> bits;
			if (hdrType == 0)
			{
				format = Rgba8888;
				bits.resize(page.texels.size() * 4);
				for (std::size_t i = 0; i < page.texels.size(); ++i)
				{
					bits[i * 4 + 0] = LinearToLightmapByte(page.texels[i].x);
					bits[i * 4 + 1] = LinearToLightmapByte(page.texels[i].y);
					bits[i * 4 + 2] = LinearToLightmapByte(page.texels[i].z);
					bits[i * 4 + 3] = std::byte{255};
				}
				return bits;
			}
			bits.resize(page.texels.size() * 8);
			auto* out = reinterpret_cast<std::uint16_t*>(bits.data());
			for (std::size_t i = 0; i < page.texels.size(); ++i)
			{
				const auto& texel = page.texels[i];
				const float channels[3] = {texel.x, texel.y, texel.z};
				for (std::size_t c = 0; c < 3; ++c)
				{
					auto linear = channels[c];
					out[i * 4 + c] = hdrType == 1 ? static_cast<std::uint16_t>(std::clamp(linear * 4096.0f, 0.0f, 65535.0f)) : Half(linear);
				}
				out[i * 4 + 3] = hdrType == 1 ? std::uint16_t{65535} : Half(1.0f);
			}
			format = hdrType == 1 ? Rgba16161616 : Rgba16161616F;
			return bits;
		}

		/// A lightmap page texture made through the material system, with a reference held. Null if it can't be
		void* MakePage(State& state, const Page& page, int hdrType)
		{
			int format = Rgba8888;
			auto bits = PageBits(page, hdrType, format);
			// every page its own name: one of the same name is found instead of made
			auto name = std::format("gmx/level_lightmaps/{}", state.uploads++);
			int flags = TextureFlags | (hdrType == 0 ? SrgbFlag : 0);
			auto* texture = Virtual<void* (*)(void*, const char*, const char*, int, int, int, int, int, std::byte*, int)>(state.materials,
				CreateTextureFromBitsSlot)(state.materials, name.c_str(), "Lightmaps", page.width, page.height, 1, format,
				static_cast<int>(bits.size()), bits.data(), flags);
			if (texture)
				Virtual<void (*)(void*)>(texture, TextureAddRefSlot)(texture);
			return texture;
		}

		bool SameName(std::string_view a, std::string_view b)
		{
			return std::ranges::equal(a, b, [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) ==
				std::tolower(static_cast<unsigned char>(y)); });
		}

		std::string_view ShaderOf(void* material)
		{
			const char* shader = Virtual<const char* (*)(void*)>(material, ShaderNameSlot)(material);
			return shader ? std::string_view(shader) : std::string_view();
		}

		/// The material a mesh is drawn with: a copy on GMX_World of one whose shader it draws, made the first time, else the
		/// material itself. Overlays' decal materials are drawn as themselves, as the engine draws them. Null for none
		void* WorldMaterial(State& state, const std::string& name)
		{
			auto* material = Virtual<void* (*)(void*, const char*, const char*, bool, const char*)>(state.materials, FindMaterialSlot)(
				state.materials, name.c_str(), "World textures", true, nullptr);
			const auto& keyValues = WorldMaterialKeyValues();
			if (!material || !state.worldShader || !keyValues.make)
				return material;
			if (auto found = state.worldMaterials.find(name); found != state.worldMaterials.end())
				return found->second ? found->second : material;

			// the mapping size precaches it, and its vars with it
			Virtual<int (*)(void*)>(material, MappingWidthSlot)(material);
			auto shader = ShaderOf(material);
			bool drawn = SameName(shader, "LightmappedGeneric") || SameName(shader, "WorldVertexTransition") ||
				SameName(shader, "Lightmapped_4WayBlend");
			void* copy = nullptr;
			bool decal = Virtual<bool (*)(void*, int)>(material, GetVarFlagSlot)(material, DecalFlag);
			if (drawn && !decal && !Virtual<bool (*)(void*)>(material, HasProxySlot)(material))
			{
				// its vars as a VMT would give them, but for its flags and matrices
				auto* vmt = keyValues.make();
				auto count = Virtual<int (*)(void*)>(material, ShaderParamCountSlot)(material);
				auto** vars = Virtual<void** (*)(void*)>(material, ShaderParamsSlot)(material);
				std::vector<void*> matrices;
				for (int i = 0; vars && i < count; ++i)
				{
					auto* var = vars[i];
					if (!var || !Virtual<bool (*)(void*)>(var, VarIsDefinedSlot)(var))
						continue;
					std::string_view varName = Virtual<const char* (*)(void*)>(var, VarNameSlot)(var);
					if (varName.starts_with("$flags"))
						continue;
					if (varName.ends_with("transform"))
					{
						matrices.push_back(var);
						continue;
					}
					if (const char* value = Virtual<const char* (*)(void*)>(var, VarStringSlot)(var))
						keyValues.set(vmt, varName.data(), value);
				}
				auto copyName = std::format("gmx_world/{}", name);
				copy = Virtual<void* (*)(void*, const char*, void*)>(state.materials, CreateMaterialSlot)(state.materials, copyName.c_str(), vmt);
				if (copy)
				{
					Virtual<int (*)(void*)>(copy, MappingWidthSlot)(copy);
					for (auto* var : matrices)
					{
						bool found = false;
						const char* varName = Virtual<const char* (*)(void*)>(var, VarNameSlot)(var);
						if (auto* to = Virtual<void* (*)(void*, const char*, bool*, bool)>(copy, FindVarSlot)(copy, varName, &found, false))
							Virtual<void (*)(void*, void*)>(to, VarCopyFromSlot)(to, var);
					}
					for (int bit = 0; bit < 32; ++bit)
					{
						auto flag = 1 << bit;
						if (Virtual<bool (*)(void*, int)>(material, GetVarFlagSlot)(material, flag))
							Virtual<void (*)(void*, int, bool)>(copy, SetVarFlagSlot)(copy, flag, true);
					}
					Virtual<void (*)(void*)>(copy, RecomputeSnapshotsSlot)(copy);
					if (SameName(ShaderOf(copy), "GMX_World"))
						Virtual<void (*)(void*)>(copy, MaterialAddRefSlot)(copy);
					else
					{
						Log::Warning("material {}: its GMX_World copy has shader {}", name, ShaderOf(copy));
						copy = nullptr;
					}
				}
			}
			state.worldMaterials.emplace(name, copy);
			return copy ? copy : material;
		}

		/// The tangents the engine gives a surface: s along the texture's u, t along its v, both across the normal
		void Tangents(std::vector<Vertex>& vertices, const std::vector<std::uint16_t>& indices)
		{
			std::vector<math::Vector3d> s(vertices.size()), t(vertices.size());
			for (std::size_t i = 0; i + 2 < indices.size(); i += 3)
			{
				const auto& a = vertices[indices[i]];
				const auto& b = vertices[indices[i + 1]];
				const auto& c = vertices[indices[i + 2]];
				auto e1 = math::Vector3d(b.position) - math::Vector3d(a.position);
				auto e2 = math::Vector3d(c.position) - math::Vector3d(a.position);
				double du1 = b.base[0] - a.base[0], dv1 = b.base[1] - a.base[1];
				double du2 = c.base[0] - a.base[0], dv2 = c.base[1] - a.base[1];
				double det = du1 * dv2 - du2 * dv1;
				if (std::abs(det) < 1e-12)
					continue;
				auto sDir = (e1 * dv2 - e2 * dv1) / det;
				auto tDir = (e2 * du1 - e1 * du2) / det;
				for (int k = 0; k < 3; ++k)
				{
					s[indices[i + k]] += sDir;
					t[indices[i + k]] += tDir;
				}
			}
			for (std::size_t v = 0; v < vertices.size(); ++v)
			{
				math::Vector3d normal(vertices[v].normal);
				auto across = s[v] - normal * math::Dot(normal, s[v]);
				if (math::LengthSqr(across) < 1e-18)
					across = std::abs(normal.z) < 0.9 ? math::Cross(normal, {0.0, 0.0, 1.0}) : math::Cross(normal, {1.0, 0.0, 0.0});
				across = math::Normalized(across);
				auto up = math::Cross(normal, across);
				if (math::Dot(up, t[v]) < 0.0)
					up = -up;
				vertices[v].tangentS = across.ToFloat();
				vertices[v].tangentT = up.ToFloat();
			}
		}

		/// Vertices and indices into a static mesh in the material's own vertex format
		void* MakeMesh(void* context, void* material, const std::vector<Vertex>& vertices, const std::vector<std::uint16_t>& indices)
		{
			// the mapping size precaches the material, which its vertex format needs
			float width = static_cast<float>(std::max(1, Virtual<int (*)(void*)>(material, MappingWidthSlot)(material)));
			float height = static_cast<float>(std::max(1, Virtual<int (*)(void*)>(material, MappingHeightSlot)(material)));
			auto format = Virtual<std::uint64_t (*)(void*)>(material, VertexFormatSlot)(material) & ~CompressedVertices;
			if (!(format & VertexPosition))
				return nullptr;
			auto* mesh = Virtual<void* (*)(void*, std::uint64_t, const char*, void*)>(context, CreateStaticMeshSlot)(context, format,
				"World Verts", material);
			if (!mesh)
				return nullptr;
			auto vertexCount = static_cast<int>(vertices.size());
			auto indexCount = static_cast<int>(indices.size());
			alignas(16) std::byte desc[DescSize]{};
			Virtual<void (*)(void*, int, int, void*)>(mesh, LockMeshSlot)(mesh, vertexCount, indexCount, desc);
			// a missing attribute has stride 0 and points at a scratch buffer
			auto attribute = [&](std::ptrdiff_t sizeAt, std::ptrdiff_t pointerAt, int vertex) -> std::byte* {
				auto stride = Get<int>(desc, sizeAt);
				auto* pointer = Get<std::byte*>(desc, pointerAt);
				return stride > 0 && pointer ? pointer + static_cast<std::ptrdiff_t>(vertex) * stride : nullptr;
			};
			for (int v = 0; v < vertexCount; ++v)
			{
				const auto& vertex = vertices[static_cast<std::size_t>(v)];
				if (auto* at = attribute(DescPositionSize, DescPosition, v))
					std::memcpy(at, &vertex.position, sizeof(vertex.position));
				if (auto* at = attribute(DescNormalSize, DescNormal, v))
					std::memcpy(at, &vertex.normal, sizeof(vertex.normal));
				if (auto* at = attribute(DescColorSize, DescColor, v))
					std::memcpy(at, &vertex.color, sizeof(vertex.color));
				if (auto* at = attribute(DescSpecularSize, DescSpecular, v))
					std::memcpy(at, &vertex.specular, sizeof(vertex.specular));
				float base[2] = {vertex.base[0] / width, vertex.base[1] / height};
				float bump[2] = {0.0f, 0.0f};
				const float* coords[3] = {base, vertex.lightmap, bump};
				for (int i = 0; i < 3; ++i)
				{
					if (auto* at = attribute(DescTexCoordSize + i * 4, DescTexCoord + i * 8, v))
						std::memcpy(at, coords[i], sizeof(float) * 2);
				}
				if (auto* at = attribute(DescTangentSSize, DescTangentS, v))
					std::memcpy(at, &vertex.tangentS, sizeof(vertex.tangentS));
				if (auto* at = attribute(DescTangentTSize, DescTangentT, v))
					std::memcpy(at, &vertex.tangentT, sizeof(vertex.tangentT));
			}
			auto first = Get<int>(desc, DescFirstVertex);
			auto* out = Get<std::uint16_t*>(desc, DescIndices);
			auto indexStride = static_cast<int>(Get<std::uint8_t>(desc, DescIndexSize));
			for (int i = 0; out && indexStride > 0 && i < indexCount; ++i)
				out[i * indexStride] = static_cast<std::uint16_t>(indices[static_cast<std::size_t>(i)] + first);
			Virtual<void (*)(void*, int, int, void*)>(mesh, UnlockMeshSlot)(mesh, vertexCount, indexCount, desc);
			return mesh;
		}

		void Grow(partition::Bounds& bounds, const math::Vector3d& point)
		{
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				bounds.min[axis] = std::min(bounds.min[axis], point[axis]);
				bounds.max[axis] = std::max(bounds.max[axis], point[axis]);
			}
		}

		constexpr partition::Bounds Empty{{1e300, 1e300, 1e300}, {-1e300, -1e300, -1e300}};

		void ReleaseWaters(void* context, GroundNode& node)
		{
			for (auto& water : node.waters)
			{
				if (context)
					Virtual<void (*)(void*, void*)>(context, DestroyStaticMeshSlot)(context, water.mesh);
				Virtual<void (*)(void*)>(water.material, MaterialReleaseSlot)(water.material);
			}
			node.waters.clear();
		}

		void Release(State& state)
		{
			if (!state.graphics)
				return;
			RenderContext context(state.materials);
			for (auto& drawn : state.graphics->drawn)
			{
				if (drawn.mesh && context)
					Virtual<void (*)(void*, void*)>(*context, DestroyStaticMeshSlot)(*context, drawn.mesh);
				Virtual<void (*)(void*)>(drawn.material, MaterialReleaseSlot)(drawn.material);
			}
			for (auto& node : state.graphics->ground.nodes)
			{
				if (node.mesh && context)
					Virtual<void (*)(void*, void*)>(*context, DestroyStaticMeshSlot)(*context, node.mesh);
				if (node.drawnMaterial)
					Virtual<void (*)(void*)>(node.drawnMaterial, MaterialReleaseSlot)(node.drawnMaterial);
				ReleaseWaters(context ? *context : nullptr, node);
			}
			for (auto* page : state.graphics->pages)
				Virtual<void (*)(void*)>(page, TextureReleaseSlot)(page);
			state.graphics.reset();
		}

		void Add(State& state, Graphics& graphics, void* context, const std::string& materialName, std::vector<Vertex>& vertices,
			const std::vector<std::uint16_t>& indices, std::size_t page, const math::Vector3d& corner)
		{
			auto* material = WorldMaterial(state, materialName);
			if (!material || vertices.empty() || indices.empty())
				return;
			Tangents(vertices, indices);
			auto* mesh = MakeMesh(context, material, vertices, indices);
			if (!mesh)
				return;
			Virtual<void (*)(void*)>(material, MaterialAddRefSlot)(material);
			Drawn drawn{mesh, material, page, Virtual<bool (*)(void*)>(material, IsTranslucentSlot)(material), corner, Empty};
			for (const auto& vertex : vertices)
				Grow(drawn.bounds, corner + math::Vector3d(vertex.position));
			graphics.drawn.push_back(drawn);
		}

		/// Light textures laid out in rows on pages, each copied where it's placed
		class Pages
		{
		public:
			std::vector<Page> pages;

			struct Place
			{
				std::size_t page = 0;
				int x = 0;
				int y = 0;
			};

			Place Add(const level::LightTexture& texture)
			{
				if (pages.empty() || x_ + texture.width > pages.back().width)
				{
					x_ = 0;
					y_ += rowHeight_;
					rowHeight_ = 0;
				}
				if (pages.empty() || fresh_ || y_ + texture.height > pages.back().height)
				{
					fresh_ = false;
					auto& page = pages.emplace_back();
					page.width = std::max(GroundPageSize, texture.width);
					page.height = std::max(GroundPageSize, texture.height);
					page.texels.assign(static_cast<std::size_t>(page.width) * page.height, math::Vector3f{});
					x_ = y_ = rowHeight_ = 0;
				}
				auto& page = pages.back();
				for (int row = 0; row < texture.height; ++row)
				{
					for (int column = 0; column < texture.width; ++column)
						page.texels[static_cast<std::size_t>(y_ + row) * page.width + static_cast<std::size_t>(x_ + column)] =
							texture.texels[static_cast<std::size_t>(row) * texture.width + column];
				}
				Place place{pages.size() - 1, x_, y_};
				x_ += texture.width;
				rowHeight_ = std::max(rowHeight_, texture.height);
				return place;
			}

			/// A page that isn't packed, as the last one: the next Add starts a page of its own
			std::size_t AddWhole(int width, int height)
			{
				auto& page = pages.emplace_back();
				page.width = width;
				page.height = height;
				page.texels.assign(static_cast<std::size_t>(width) * height, math::Vector3f{});
				fresh_ = true;
				return pages.size() - 1;
			}

		private:
			int x_ = 0;
			int y_ = 0;
			int rowHeight_ = 0;
			bool fresh_ = false;
		};

		/// An instance model's shape for its shadow: its least detailed level as triangles, three points each
		std::optional<std::vector<math::Vector3f>> ShadowShape(const std::string& model)
		{
			auto base = Normalized(model);
			if (base.ends_with(".mdl"))
				base.resize(base.size() - 4);
			auto mdl = ReadGameFile(base + ".mdl");
			auto vvd = ReadGameFile(base + ".vvd");
			auto vtx = ReadGameFile(base + ".dx90.vtx");
			if (!mdl || !vvd || !vtx)
				return std::nullopt;
			auto studio = world::ParseStudioModel(*mdl, *vvd, *vtx);
			if (!studio)
				return std::nullopt;
			int coarsest = 0;
			for (std::size_t lod = 0; lod < studio->switchPoints.size(); ++lod)
			{
				if (studio->switchPoints[lod] >= 0.0f)
					coarsest = static_cast<int>(lod);
			}
			if (coarsest > 0)
			{
				if (auto coarse = world::ParseStudioModel(*mdl, *vvd, *vtx, coarsest))
					studio = std::move(coarse);
			}
			std::vector<math::Vector3f> triangles;
			for (const auto& mesh : studio->meshes)
			{
				for (auto index : mesh.indices)
					triangles.push_back(mesh.vertices[index].position);
			}
			return triangles;
		}

		/// MASK_OPAQUE
		constexpr std::uint32_t MaskOpaque = 0x4081;
		/// A lamp lights a prop when what's in the way stops a trace to it at most this short, as the engine's test does
		constexpr double LampBlockedSlack = 8.0;

		/// How far from the eye, in its own sizes, a node gives way to its children
		constexpr double GroundSplit = 2.5;
		/// World units a sea's texture's texel spans, Hammer's default scale
		constexpr double SeaTexelSize = 0.25;

		/// Whether a sea's surface is over a square of ground that's lowest at low
		bool SeaOver(const gmxmap::Sea& sea, double x0, double y0, double x1, double y1, double low)
		{
			return low < sea.surface && sea.areaMin[0] < x1 && sea.areaMax[0] > x0 && sea.areaMin[1] < y1 && sea.areaMax[1] > y0;
		}

		/// Ground meshes made a frame, and kept at most
		constexpr int GroundMeshesPerFrame = 48;
		constexpr int GroundMeshesKept = 3072;
		/// Nodes this many levels below the roots have their meshes from the start, and keep them
		constexpr int GroundLevelsKept = 4;
		/// 16 bit indices
		constexpr std::size_t MeshVertexLimit = 65536;

		/// A ground node mesh's vertices: its samples, then two for each edge cell of its skirts
		std::size_t GroundVertices(std::uint32_t samplesPerColumn)
		{
			std::size_t n = samplesPerColumn;
			return n * n + 8 * (n - 1);
		}

		std::uint64_t NodeKey(int level, std::int32_t x, std::int32_t y)
		{
			return (static_cast<std::uint64_t>(level) << 58) | ((static_cast<std::uint64_t>(static_cast<std::uint32_t>(x)) & 0x1FFFFFFF) << 29) |
				(static_cast<std::uint64_t>(static_cast<std::uint32_t>(y)) & 0x1FFFFFFF);
		}

		/// A sample of the whole heightfield, counted from the origin: its column and its place in it. A sample on a column's
		/// edge is in either column there
		struct GroundSample
		{
			const level::Column* column = nullptr;
			std::uint32_t i = 0;
			std::uint32_t j = 0;
		};

		std::int64_t FloorDivide(std::int64_t a, std::int64_t b)
		{
			return a >= 0 ? a / b : -((-a + b - 1) / b);
		}

		GroundSample SampleAt(const level::Level& level, std::int64_t gx, std::int64_t gy)
		{
			std::int64_t cells = level.world.samplesPerColumn - 1;
			auto cx = FloorDivide(gx, cells), cy = FloorDivide(gy, cells);
			auto i = gx - cx * cells, j = gy - cy * cells;
			for (int k = 0; k < 4; ++k)
			{
				bool left = k & 1, down = k & 2;
				if ((left && i != 0) || (down && j != 0))
					continue;
				if (const auto* column = level.ColumnAt(static_cast<std::int32_t>(cx - left), static_cast<std::int32_t>(cy - down)))
					return {column, static_cast<std::uint32_t>(left ? cells : i), static_cast<std::uint32_t>(down ? cells : j)};
			}
			return {};
		}

		/// The light of a column's texture at a point in the world, between its texels
		math::Vector3f ColumnLightAt(const level::Level& level, const level::LevelLight& light, double x, double y)
		{
			auto cx = level.TileIndexOf(x), cy = level.TileIndexOf(y);
			const auto* column = level.ColumnAt(cx, cy);
			if (!column)
				column = level.ColumnAt(level.TileIndexOf(x - 1.0), level.TileIndexOf(y - 1.0));
			if (!column)
				return {};
			const auto& texture = light.columns[static_cast<std::size_t>(column - level.columns.data())];
			double spacing = level.TileSize() / std::max(texture.width - 1, 1);
			double u = std::clamp((x - column->record.index[0] * level.TileSize()) / spacing, 0.0, texture.width - 1.0);
			double v = std::clamp((y - column->record.index[1] * level.TileSize()) / spacing, 0.0, texture.height - 1.0);
			int i = std::min(static_cast<int>(u), texture.width - 2), j = std::min(static_cast<int>(v), texture.height - 2);
			i = std::max(i, 0);
			j = std::max(j, 0);
			double fu = std::clamp(u - i, 0.0, 1.0), fv = std::clamp(v - j, 0.0, 1.0);
			auto at = [&](int a, int b) {
				return math::Vector3d(texture.texels[static_cast<std::size_t>(std::min(b, texture.height - 1)) * texture.width +
					static_cast<std::size_t>(std::min(a, texture.width - 1))]);
			};
			auto bottom = at(i, j) * (1.0 - fu) + at(i + 1, j) * fu;
			auto top = at(i, j + 1) * (1.0 - fu) + at(i + 1, j + 1) * fu;
			return (bottom * (1.0 - fv) + top * fv).ToFloat();
		}

		/// The columns as the quadtree's leaves, their light packed, and the nodes above them up to one root, each with a light
		/// block of a texel per vertex taken from the columns' light
		void BuildGround(const level::Level& level, const level::LevelLight& light, Pages& packed, Ground& ground)
		{
			const auto& world = level.world;
			if (level.columns.empty())
				return;
			std::unordered_map<std::uint64_t, std::int32_t> index;
			// largest first
			std::vector<std::size_t> order(level.columns.size());
			std::iota(order.begin(), order.end(), std::size_t{0});
			std::ranges::stable_sort(order, [&](std::size_t a, std::size_t b) { return light.columns[a].height > light.columns[b].height; });
			std::vector<Pages::Place> places(level.columns.size());
			for (auto c : order)
				places[c] = packed.Add(light.columns[c]);
			for (std::size_t c = 0; c < level.columns.size(); ++c)
			{
				const auto& column = level.columns[c];
				const auto& texture = light.columns[c];
				auto place = places[c];
				GroundNode node;
				node.x = column.record.index[0];
				node.y = column.record.index[1];
				node.material = column.record.material;
				node.bounds = {{node.x * world.tileSize, node.y * world.tileSize, column.record.heightMin * world.heightScale + world.heightOffset},
					{(node.x + 1) * world.tileSize, (node.y + 1) * world.tileSize, column.record.heightMax * world.heightScale + world.heightOffset}};
				node.lightPage = place.page;
				node.lightX = place.x;
				node.lightY = place.y;
				node.lightSpacing = world.tileSize / std::max(texture.width - 1, 1);
				// up to the surfaces of the seas over it, which show where the seabed is out of view
				for (const auto& sea : level.seas)
				{
					if (SeaOver(sea, node.bounds.min.x, node.bounds.min.y, node.bounds.max.x, node.bounds.max.y, node.bounds.min.z))
						node.bounds.max.z = std::max(node.bounds.max.z, sea.surface);
				}
				index.emplace(NodeKey(0, node.x, node.y), static_cast<std::int32_t>(ground.nodes.size()));
				ground.nodes.push_back(node);
			}
			auto cells = static_cast<int>(world.samplesPerColumn - 1);
			std::size_t levelStart = 0;
			for (int levelIndex = 1;; ++levelIndex)
			{
				auto levelEnd = ground.nodes.size();
				// up to where nothing merges any more: one root, or one each side of 0, where halving keeps -1 at -1
				std::unordered_map<std::uint64_t, int> parents;
				for (auto n = levelStart; n < levelEnd; ++n)
					++parents[NodeKey(levelIndex, ground.nodes[n].x >> 1, ground.nodes[n].y >> 1)];
				if (levelEnd - levelStart <= 1 || parents.size() == levelEnd - levelStart)
				{
					for (auto n = levelStart; n < levelEnd; ++n)
						ground.roots.push_back(static_cast<std::int32_t>(n));
					break;
				}
				for (auto n = levelStart; n < levelEnd; ++n)
				{
					auto child = ground.nodes[n];
					std::int32_t px = child.x >> 1, py = child.y >> 1;
					auto key = NodeKey(levelIndex, px, py);
					auto [found, added] = index.try_emplace(key, static_cast<std::int32_t>(ground.nodes.size()));
					if (added)
					{
						GroundNode parent;
						parent.level = levelIndex;
						parent.x = px;
						parent.y = py;
						parent.material = child.material;
						parent.bounds = child.bounds;
						ground.nodes.push_back(parent);
					}
					auto& parent = ground.nodes[static_cast<std::size_t>(found->second)];
					parent.children[static_cast<std::size_t>((child.x & 1) | ((child.y & 1) << 1))] = static_cast<std::int32_t>(n);
					for (std::size_t axis = 0; axis < 3; ++axis)
					{
						parent.bounds.min[axis] = std::min(parent.bounds.min[axis], child.bounds.min[axis]);
						parent.bounds.max[axis] = std::max(parent.bounds.max[axis], child.bounds.max[axis]);
					}
				}
				for (auto n = levelEnd; n < ground.nodes.size(); ++n)
				{
					auto& node = ground.nodes[n];
					double size = world.tileSize * static_cast<double>(1ll << node.level);
					double cell = size / cells;
					level::LightTexture block{cells + 1, cells + 1, {}};
					for (int j = 0; j <= cells; ++j)
						for (int i = 0; i <= cells; ++i)
							block.texels.push_back(ColumnLightAt(level, light, node.x * size + i * cell, node.y * size + j * cell));
					auto place = packed.Add(block);
					node.lightPage = place.page;
					node.lightX = place.x;
					node.lightY = place.y;
					node.lightSpacing = cell;
				}
				levelStart = levelEnd;
			}
		}

		/// A node's mesh: its cells from every 2^level-th sample, and skirts hanging from its edges that hide the cracks against
		/// coarser neighbours
		void MakeGroundMesh(State& state, void* context, const level::Level& level, const Graphics& graphics, GroundNode& node)
		{
			const auto& world = level.world;
			auto cells = static_cast<std::int64_t>(world.samplesPerColumn - 1);
			std::int64_t step = 1ll << node.level;
			double size = world.tileSize * static_cast<double>(step);
			double cell = world.heightSpacing * static_cast<double>(step);
			math::Vector3d corner{node.x * size, node.y * size, 0.0};
			auto* material = WorldMaterial(state, level.MaterialName(node.material));
			if (!material)
				return;
			double texelSize = world.groundTexelSize > 0.0f ? world.groundTexelSize : 1.0;
			double textureWidth = std::max(1, Virtual<int (*)(void*)>(material, MappingWidthSlot)(material));
			double textureHeight = std::max(1, Virtual<int (*)(void*)>(material, MappingHeightSlot)(material));
			double originU = std::floor(corner.x / texelSize / textureWidth) * textureWidth;
			double originV = std::floor(-corner.y / texelSize / textureHeight) * textureHeight;
			auto [pageWidth, pageHeight] = graphics.pageSizes[node.lightPage];

			std::int64_t baseX = node.x * cells * step, baseY = node.y * cells * step;
			auto sample = [&](std::int64_t i, std::int64_t j) { return SampleAt(level, baseX + i * step, baseY + j * step); };
			auto height = [&](std::int64_t i, std::int64_t j, double fallback) {
				auto at = sample(i, j);
				return at.column ? level.SampleHeight(*at.column, at.i, at.j) : fallback;
			};
			if (GroundVertices(world.samplesPerColumn) > MeshVertexLimit)
				return;
			auto n = static_cast<int>(cells + 1);
			std::vector<Vertex> vertices;
			std::vector<std::uint16_t> indices;
			std::vector<bool> present(static_cast<std::size_t>(n) * n);
			for (int j = 0; j < n; ++j)
			{
				for (int i = 0; i < n; ++i)
				{
					auto at = sample(i, j);
					present[static_cast<std::size_t>(j) * n + i] = at.column != nullptr;
					double h = at.column ? level.SampleHeight(*at.column, at.i, at.j) : node.bounds.min.z;
					Vertex out;
					math::Vector3d p{i * cell, j * cell, h};
					out.position = p.ToFloat();
					double dx = (height(i + 1, j, h) - height(i - 1, j, h)) / (2.0 * cell);
					double dy = (height(i, j + 1, h) - height(i, j - 1, h)) / (2.0 * cell);
					out.normal = math::Normalized(math::Vector3d{-dx, -dy, 1.0}).ToFloat();
					out.base[0] = static_cast<float>((corner.x + p.x) / texelSize - originU);
					out.base[1] = static_cast<float>(-(corner.y + p.y) / texelSize - originV);
					out.lightmap[0] = static_cast<float>((node.lightX + p.x / node.lightSpacing + 0.5) / pageWidth);
					out.lightmap[1] = static_cast<float>((node.lightY + p.y / node.lightSpacing + 0.5) / pageHeight);
					if (at.column)
					{
						auto b = (static_cast<std::size_t>(at.j) * world.samplesPerColumn + at.i) * 3;
						out.specular = (static_cast<std::uint32_t>(at.column->blend[b + 2]) << 24) |
							(static_cast<std::uint32_t>(at.column->blend[b]) << 8) | at.column->blend[b + 1];
					}
					vertices.push_back(out);
				}
			}
			auto vertex = [n](int i, int j) { return static_cast<std::uint16_t>(j * n + i); };
			for (int j = 0; j + 1 < n; ++j)
			{
				for (int i = 0; i + 1 < n; ++i)
				{
					auto at = [&](int a, int b) { return present[static_cast<std::size_t>(b) * n + a]; };
					if (!at(i, j) || !at(i + 1, j) || !at(i, j + 1) || !at(i + 1, j + 1))
						continue;
					auto corner00 = sample(i, j);
					if (level.IsHole(*corner00.column, std::min(corner00.i, static_cast<std::uint32_t>(cells - 1)),
							std::min(corner00.j, static_cast<std::uint32_t>(cells - 1))))
						continue;
					// clockwise seen from above
					indices.insert(indices.end(), {vertex(i, j), vertex(i + 1, j + 1), vertex(i + 1, j), vertex(i, j), vertex(i, j + 1),
						vertex(i + 1, j + 1)});
				}
			}
			// skirts: each edge's vertices again lower, faces both ways. As deep as the node's ground rises, at most a cell
			double skirtDepth = std::min(cell, node.bounds.max.z - node.bounds.min.z + 64.0);
			auto skirt = [&](int i0, int j0, int di, int dj) {
				for (int k = 0; k + 1 < n; ++k)
				{
					int ai = i0 + di * k, aj = j0 + dj * k, bi = ai + di, bj = aj + dj;
					if (!present[static_cast<std::size_t>(aj) * n + ai] || !present[static_cast<std::size_t>(bj) * n + bi])
						continue;
					auto top0 = vertex(ai, aj), top1 = vertex(bi, bj);
					auto low0 = static_cast<std::uint16_t>(vertices.size());
					for (auto from : {top0, top1})
					{
						auto lowered = vertices[from];
						lowered.position.z -= static_cast<float>(skirtDepth);
						vertices.push_back(lowered);
					}
					auto low1 = static_cast<std::uint16_t>(low0 + 1);
					indices.insert(indices.end(), {top0, top1, low1, top0, low1, low0, top0, low1, top1, top0, low0, low1});
				}
			};
			skirt(0, 0, 1, 0);
			skirt(0, n - 1, 1, 0);
			skirt(0, 0, 0, 1);
			skirt(n - 1, 0, 0, 1);
			if (indices.empty())
				return;
			Tangents(vertices, indices);
			node.mesh = MakeMesh(context, material, vertices, indices);
			if (node.mesh)
			{
				Virtual<void (*)(void*)>(material, MaterialAddRefSlot)(material);
				node.drawnMaterial = material;
			}
		}

		/// The surfaces of the seas over a node's ground: a quad over the part of the node each covers, and one facing down
		/// with its underside material
		void MakeSeaMeshes(State& state, void* context, const level::Level& level, GroundNode& node)
		{
			if (!node.waters.empty())
				return;
			double size = level.world.tileSize * static_cast<double>(1ll << node.level);
			math::Vector3d corner{node.x * size, node.y * size, 0.0};
			for (const auto& sea : level.seas)
			{
				if (!SeaOver(sea, corner.x, corner.y, corner.x + size, corner.y + size, node.bounds.min.z))
					continue;
				double x0 = std::max(corner.x, sea.areaMin[0]) - corner.x, x1 = std::min(corner.x + size, sea.areaMax[0]) - corner.x;
				double y0 = std::max(corner.y, sea.areaMin[1]) - corner.y, y1 = std::min(corner.y + size, sea.areaMax[1]) - corner.y;
				for (bool underside : {false, true})
				{
					auto materialIndex = underside ? sea.undersideMaterial : sea.surfaceMaterial;
					if (materialIndex == gmxmap::NoIndex)
						continue;
					auto* material = WorldMaterial(state, level.MaterialName(materialIndex));
					if (!material)
						continue;
					double textureWidth = std::max(1, Virtual<int (*)(void*)>(material, MappingWidthSlot)(material));
					double textureHeight = std::max(1, Virtual<int (*)(void*)>(material, MappingHeightSlot)(material));
					double originU = std::floor(corner.x / SeaTexelSize / textureWidth) * textureWidth;
					double originV = std::floor(-corner.y / SeaTexelSize / textureHeight) * textureHeight;
					std::vector<Vertex> vertices;
					for (auto [x, y] : {std::pair{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}})
					{
						Vertex vertex;
						vertex.position = math::Vector3d{x, y, sea.surface}.ToFloat();
						vertex.normal = {0.0f, 0.0f, underside ? -1.0f : 1.0f};
						vertex.base[0] = static_cast<float>((corner.x + x) / SeaTexelSize - originU);
						vertex.base[1] = static_cast<float>(-(corner.y + y) / SeaTexelSize - originV);
						vertices.push_back(vertex);
					}
					// clockwise from the side it faces
					std::vector<std::uint16_t> indices = underside ? std::vector<std::uint16_t>{0, 1, 2, 0, 2, 3} : std::vector<std::uint16_t>{0, 2, 1, 0, 3, 2};
					Tangents(vertices, indices);
					auto* mesh = MakeMesh(context, material, vertices, indices);
					if (!mesh)
						continue;
					Virtual<void (*)(void*)>(material, MaterialAddRefSlot)(material);
					node.waters.push_back({mesh, material, sea.surface, underside});
				}
			}
		}

		/// The water over the nodes drawn in this view, the side the eye is on
		void DrawWaters(State& state, void* c, const math::Vector3d& frame, const math::Vector3d& eye)
		{
			auto& ground = state.graphics->ground;
			const auto& world = state.level->world;
			for (auto n : ground.watered)
			{
				const auto& node = ground.nodes[static_cast<std::size_t>(n)];
				double size = world.tileSize * static_cast<double>(1ll << node.level);
				auto offset = math::Vector3d{node.x * size, node.y * size, 0.0} - frame;
				for (const auto& water : node.waters)
				{
					if (water.underside != (eye.z < water.surface))
						continue;
					Virtual<void (*)(void*, void*, void*)>(c, BindSlot)(c, water.material, nullptr);
					Virtual<void (*)(void*)>(c, PushMatrixSlot)(c);
					Virtual<void (*)(void*, float, float, float)>(c, TranslateSlot)(c, static_cast<float>(offset.x), static_cast<float>(offset.y),
						static_cast<float>(offset.z));
					Virtual<void (*)(void*, int, int)>(water.mesh, DrawSlot)(water.mesh, -1, 0);
					Virtual<void (*)(void*)>(c, PopMatrixSlot)(c);
				}
			}
		}

		void Build(State& state, const level::Level& level)
		{
			auto started = std::chrono::steady_clock::now();
			RenderContext context(state.materials);
			if (!context)
				return;
			int hdrType = HdrType(state);
			auto entities = world::ParseKeyValueBlocks(level.entities);
			auto sky = world::SkyLightOf(entities, hdrType != 0).value_or(world::SkyLight{});
			state.sky = sky;
			auto graphics = std::make_unique<Graphics>();

			// the light, worked out on every core
			std::vector<std::optional<std::vector<math::Vector3f>>> shapes(level.models.size());
			for (const auto& instance : level.instances)
			{
				auto& shape = shapes[instance.model];
				const auto& model = level.models[instance.model];
				if (!shape && (instance.flags & gmxmap::InstanceCastsShadows) && model.kind == gmxmap::StudioModel)
					shape = ShadowShape(level.String(model.name)).value_or(std::vector<math::Vector3f>{});
			}
			auto lightStarted = std::chrono::steady_clock::now();
			auto threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
			auto lamps = world::LampsOf(entities, hdrType != 0);
			state.worldLights.clear();
			for (const auto& lamp : lamps)
				state.worldLights.push_back(world::ExportedLight(lamp, hdrType != 0));
			auto light = level::LightLevel(level, sky, lamps, [&](std::uint32_t model) -> const std::vector<math::Vector3f>* {
				return shapes[model] && !shapes[model]->empty() ? &*shapes[model] : nullptr;
			}, threads);
			state.bounce = std::make_shared<const level::BounceProbes>(std::move(light.probes));
			Log::Info("map {}: lit with {} lamps in {:.0f} ms on {} threads", level.name, lamps.size(),
				std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - lightStarted).count(), threads);

			Pages packed;
			// meshes without charts look up the luxel of their direction on a page of their own
			std::optional<std::size_t> directionPage;
			std::unordered_map<std::uint32_t, int> luxelOf;
			auto directionLuxel = [&](std::uint32_t packedNormal, const math::Vector3d& normal) {
				if (!directionPage)
					directionPage = packed.AddWhole(DirectionPageSize, DirectionPageSize);
				auto [found, added] = luxelOf.try_emplace(packedNormal, static_cast<int>(luxelOf.size()));
				if (found->second >= DirectionPageSize * DirectionPageSize)
					found->second = 0;
				else if (added)
					packed.pages[*directionPage].texels[static_cast<std::size_t>(found->second)] = level::SurfaceLight(sky, normal, 1.0);
				return found->second;
			};

			std::vector<Vertex> vertices;
			std::vector<std::uint16_t> indices;
			for (const auto& tile : level.tiles)
			{
				auto corner = level.Corner(tile);
				for (std::uint32_t m = 0; m < tile.meshCount; ++m)
				{
					auto meshIndex = tile.meshFirst + m;
					const auto& mesh = level.meshes[meshIndex];
					const auto& chart = light.meshes[meshIndex];
					std::optional<Pages::Place> place;
					if (chart.width > 0 && chart.height > 0)
						place = packed.Add(chart);
					vertices.clear();
					indices.clear();
					std::size_t page = 0;
					for (std::uint32_t v = 0; v < mesh.vertexCount; ++v)
					{
						const auto& in = level.vertices[mesh.vertexFirst + v];
						Vertex out;
						out.position = {in.position[0], in.position[1], in.position[2]};
						float nx = 0, ny = 0, nz = 0;
						gmxmap::UnpackNormal(in.normal, nx, ny, nz);
						auto normal = math::Normalized(math::Vector3d{nx, ny, nz});
						out.normal = normal.ToFloat();
						out.base[0] = in.uv[0];
						out.base[1] = in.uv[1];
						if (place)
						{
							page = place->page;
							const auto& target = packed.pages[page];
							out.lightmap[0] = (static_cast<float>(place->x) + in.luxel[0]) / static_cast<float>(target.width);
							out.lightmap[1] = (static_cast<float>(place->y) + in.luxel[1]) / static_cast<float>(target.height);
						}
						else
						{
							auto at = directionLuxel(in.normal, normal);
							page = *directionPage;
							out.lightmap[0] = (static_cast<float>(at % DirectionPageSize) + 0.5f) / DirectionPageSize;
							out.lightmap[1] = (static_cast<float>(at / DirectionPageSize) + 0.5f) / DirectionPageSize;
						}
						out.color = in.colour;
						out.specular = in.blend;
						vertices.push_back(out);
					}
					for (std::uint32_t i = 0; i < mesh.indexCount; ++i)
						indices.push_back(static_cast<std::uint16_t>(level.indices[mesh.indexFirst + i]));
					Add(state, *graphics, *context, level.MaterialName(mesh.material), vertices, indices, page, corner);
				}
			}

			// the columns' light, and the ground's quadtree over them
			if (!level.columns.empty() && GroundVertices(level.world.samplesPerColumn) > MeshVertexLimit)
				Log::Error("map {}: its ground columns have {} samples a side, more than a mesh holds, so the ground isn't drawn", level.name,
					level.world.samplesPerColumn);
			BuildGround(level, light, packed, graphics->ground);
			auto& pages = packed.pages;

			for (auto& page : pages)
			{
				auto* texture = MakePage(state, page, hdrType);
				if (!texture)
				{
					Log::Error("map {}: a lightmap page wasn't made, its world isn't drawn", level.name);
					state.graphics = std::move(graphics);
					Release(state);
					return;
				}
				graphics->pages.push_back(texture);
				graphics->pageSizes.emplace_back(page.width, page.height);
				page.texels = {};
			}

			// the coarsest levels, made up front and kept
			auto& ground = graphics->ground;
			int top = 0;
			for (auto root : ground.roots)
				top = std::max(top, ground.nodes[static_cast<std::size_t>(root)].level);
			for (auto& node : ground.nodes)
			{
				if (node.level < top - GroundLevelsKept)
					continue;
				MakeGroundMesh(state, *context, level, *graphics, node);
				MakeSeaMeshes(state, *context, level, node);
				node.kept = true;
				ground.meshes += node.mesh ? 1 : 0;
			}

			// the instances, a set of static props per tile at its corner
			auto sun = SunOf(sky);
			world::LightCube cube;
			auto ambient = world::OpenGroundAmbient(sky, level::GroundReflectivity);
			for (std::size_t face = 0; face < 6; ++face)
				cube.faces[face] = ambient[face].ToFloat();
			auto lighting = world::ModelLighting::OpenSky(cube);
			std::vector<world::Prop> props;
			for (const auto& tile : level.tiles)
			{
				if (!tile.instanceCount)
					continue;
				auto corner = level.Corner(tile);
				props.clear();
				for (std::uint32_t i = 0; i < tile.instanceCount; ++i)
				{
					const auto& instance = level.instances[tile.instanceFirst + i];
					const auto& model = level.models[instance.model];
					if (model.kind != gmxmap::StudioModel)
						continue;
					world::Prop prop;
					prop.model = level.String(model.name);
					prop.origin = math::Vector3d{instance.origin[0], instance.origin[1], instance.origin[2]} - corner;
					prop.angles = level::InstanceAngles(instance);
					prop.scale = instance.scale;
					prop.skin = static_cast<int>(instance.skin);
					prop.fadeMin = instance.fadeMax > 0.0f ? instance.fadeMin : -1.0f;
					prop.fadeMax = instance.fadeMax;
					props.push_back(std::move(prop));
				}
				if (auto made = StaticPropsOf(props, lighting, sun))
				{
					graphics->props.push_back({made, corner, 0});
					graphics->propBounds.push_back(level.BoundsOf(tile));
				}
			}

			// each prop's ambient from just over its top, where its own shape doesn't hide the sky
			std::vector<math::Vector3d> probes;
			for (const auto& placement : graphics->props)
			{
				auto points = LightingPoints(*placement.props);
				auto tops = PropTops(*placement.props);
				for (std::size_t i = 0; i < points.size() && i < tops.size(); ++i)
					probes.push_back(placement.origin + math::Vector3d{points[i].x, points[i].y, tops[i] + 8.0});
			}
			auto probesStarted = std::chrono::steady_clock::now();
			auto cubes = level::AmbientCubes(level, sky, [&](std::uint32_t model) -> const std::vector<math::Vector3f>* {
				return shapes[model] && !shapes[model]->empty() ? &*shapes[model] : nullptr;
			}, probes, threads);
			for (std::size_t i = 0; i < cubes.size(); ++i)
				state.bounce->AddTo(probes[i], cubes[i]);
			std::size_t nextCube = 0;
			for (std::size_t p = 0; p < graphics->props.size(); ++p)
			{
				auto& placement = graphics->props[p];
				// the lamps that reach the tile, in the props' coordinates
				const auto& tileBounds = graphics->propBounds[p];
				std::vector<world::ModelLight> reaching;
				std::vector<math::Vector3d> reachingOrigins;
				for (const auto& worldLight : state.worldLights)
				{
					const auto& o = worldLight.origin;
					math::Vector3d closest{std::clamp(o.x, tileBounds.min.x, tileBounds.max.x), std::clamp(o.y, tileBounds.min.y, tileBounds.max.y),
						std::clamp(o.z, tileBounds.min.z, tileBounds.max.z)};
					if (math::Length(closest - o) > worldLight.radius)
						continue;
					reachingOrigins.push_back(o);
					auto placed = worldLight;
					placed.origin = o - placement.origin;
					reaching.push_back(placed);
				}
				// a lamp gets to a prop where a trace through the map stops at most LampBlockedSlack short of it
				auto reaches = [&](int index, const math::Vector3d& point) {
					if (index == world::SunLight)
						return true;
					auto from = point + placement.origin;
					auto delta = reachingOrigins[static_cast<std::size_t>(index)] - from;
					auto hit = level::Trace(level, from, delta, {}, MaskOpaque);
					return (1.0 - hit.fraction) * math::Length(delta) <= LampBlockedSlack;
				};
				auto points = LightingPoints(*placement.props);
				std::vector<world::ModelLightState> states;
				for (const auto& point : points)
				{
					auto open = world::ModelLighting::OpenSky(nextCube < cubes.size() ? cubes[nextCube++] : cube, reaching);
					states.push_back(world::LightModel(open, point, sun, reaches));
				}
				placement.props = Relit(*placement.props, states, std::move(reaching));
			}
			Log::Info("map {}: {} props' ambient light in {:.0f} ms", level.name, probes.size(),
				std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - probesStarted).count());

			Log::Info("map {}: {} meshes, {} ground nodes ({} drawn from the start), {} lightmap pages and {} prop sets made in {:.0f} ms",
				level.name, graphics->drawn.size(), ground.nodes.size(), ground.meshes, graphics->pages.size(), graphics->props.size(),
				std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
			state.graphics = std::move(graphics);
		}

		/// Where the engine sets mat_fullbright 1 for a map without lighting data: after printing "Level unlit", lea rcx,
		/// mat_fullbright then call ConVar::SetValue(int) (engine.dll 0x1800f05b2 in 2026.12.03). A GMX map's stub is such a
		/// map, and GMX lights its world
		void FindFullbright(State& state)
		{
			auto engine = platform::FindLoadedModule("engine.dll");
			if (!engine)
				return;
			constexpr std::string_view Message = "Level unlit, setting 'mat_fullbright 1'\n";
			auto image = engine->image;
			auto text = std::search(image.begin(), image.end(), reinterpret_cast<const std::byte*>(Message.data()),
				reinterpret_cast<const std::byte*>(Message.data() + Message.size()));
			if (text == image.end())
			{
				Log::Warning("level renderer: engine.dll has no \"Level unlit\" message, mat_fullbright stays as the engine sets it");
				return;
			}
			auto message = engine->base + static_cast<std::uintptr_t>(text - image.begin());
			auto code = reinterpret_cast<std::uintptr_t>(engine->code.data());
			for (std::size_t i = 0; i + 7 <= engine->code.size(); ++i)
			{
				auto at = code + i;
				// lea rcx, [rip + message]
				if (ReadAt<std::uint8_t>(at) != 0x48 || ReadAt<std::uint8_t>(at + 1) != 0x8D || ReadAt<std::uint8_t>(at + 2) != 0x0D ||
					RelativeTarget(at + 3) != message)
					continue;
				for (std::uintptr_t next = at + 7; next < at + 0x40; ++next)
				{
					if (ReadAt<std::uint8_t>(next) == 0x48 && ReadAt<std::uint8_t>(next + 1) == 0x8D && ReadAt<std::uint8_t>(next + 2) == 0x0D)
					{
						auto call = CallTarget(next + 7);
						if (!call)
							break;
						state.fullbright = reinterpret_cast<void*>(RelativeTarget(next + 3));
						state.setFullbright = reinterpret_cast<SetIntValueFn>(*call);
						return;
					}
				}
				break;
			}
			Log::Warning("level renderer: mat_fullbright not found after the \"Level unlit\" message, it stays as the engine sets it");
		}

		/// Whether any of the box is inside every plane
		bool InView(const std::array<engine::FrustumPlane, 6>& frustum, const math::Vector3d& mins, const math::Vector3d& maxs)
		{
			for (const auto& plane : frustum)
			{
				math::Vector3d corner{plane.normal.x >= 0.0f ? maxs.x : mins.x, plane.normal.y >= 0.0f ? maxs.y : mins.y,
					plane.normal.z >= 0.0f ? maxs.z : mins.z};
				if (math::Dot(math::Vector3d(plane.normal), corner) < plane.distance)
					return false;
			}
			return true;
		}

		/// The nodes to draw from the eye: a node near enough gives way to its children once they all have meshes. Those
		/// without one are asked for
		void DrawGround(State& state, void* c, const math::Vector3d& frame, const math::Vector3d& eye,
			const std::function<bool(const partition::Bounds&)>& visible)
		{
			auto& ground = state.graphics->ground;
			const auto& world = state.level->world;
			auto ask = [&](std::int32_t n) {
				auto& node = ground.nodes[static_cast<std::size_t>(n)];
				if (!node.mesh && node.wanted != ground.frame)
				{
					node.wanted = ground.frame;
					ground.requests.push_back(n);
				}
			};
			ground.watered.clear();
			std::vector<std::int32_t> stack(ground.roots.begin(), ground.roots.end());
			while (!stack.empty())
			{
				auto n = stack.back();
				stack.pop_back();
				auto& node = ground.nodes[static_cast<std::size_t>(n)];
				if (!visible(node.bounds))
					continue;
				math::Vector3d nearest{std::clamp(eye.x, node.bounds.min.x, node.bounds.max.x), std::clamp(eye.y, node.bounds.min.y, node.bounds.max.y),
					std::clamp(eye.z, node.bounds.min.z, node.bounds.max.z)};
				double size = world.tileSize * static_cast<double>(1ll << node.level);
				bool split = node.level > 0 && math::Length(nearest - eye) < GroundSplit * size;
				if (split)
				{
					bool ready = true;
					for (auto child : node.children)
					{
						if (child >= 0 && !ground.nodes[static_cast<std::size_t>(child)].mesh)
						{
							ask(child);
							ready = false;
						}
					}
					if (ready || !node.mesh)
					{
						for (auto child : node.children)
						{
							if (child >= 0)
								stack.push_back(child);
						}
						continue;
					}
				}
				if (!node.mesh)
				{
					ask(n);
					continue;
				}
				node.used = ground.frame;
				if (!node.waters.empty())
					ground.watered.push_back(n);
				Virtual<void (*)(void*, void*, void*)>(c, BindSlot)(c, node.drawnMaterial, nullptr);
				Virtual<void (*)(void*, void*)>(c, BindLightmapTextureSlot)(c, state.graphics->pages[node.lightPage]);
				auto offset = math::Vector3d{node.x * size, node.y * size, 0.0} - frame;
				Virtual<void (*)(void*)>(c, PushMatrixSlot)(c);
				Virtual<void (*)(void*, float, float, float)>(c, TranslateSlot)(c, static_cast<float>(offset.x), static_cast<float>(offset.y),
					static_cast<float>(offset.z));
				Virtual<void (*)(void*, int, int)>(node.mesh, DrawSlot)(node.mesh, -1, 0);
				Virtual<void (*)(void*)>(c, PopMatrixSlot)(c);
			}
		}

		/// The asked for nodes' meshes, coarsest first, a few a frame. Past the budget the least recently drawn are let go
		void UpdateGround(State& state)
		{
			if (!state.graphics || !state.level)
				return;
			auto& ground = state.graphics->ground;
			++ground.frame;
			if (ground.requests.empty())
				return;
			RenderContext context(state.materials);
			if (!context)
				return;
			std::ranges::sort(ground.requests, [&](std::int32_t a, std::int32_t b) {
				return ground.nodes[static_cast<std::size_t>(a)].level > ground.nodes[static_cast<std::size_t>(b)].level;
			});
			int made = 0;
			for (auto n : ground.requests)
			{
				auto& node = ground.nodes[static_cast<std::size_t>(n)];
				if (node.mesh)
					continue;
				if (made++ >= GroundMeshesPerFrame)
					break;
				MakeGroundMesh(state, *context, *state.level, *state.graphics, node);
				MakeSeaMeshes(state, *context, *state.level, node);
				if (node.mesh)
					++ground.meshes;
			}
			ground.requests.clear();
			if (ground.meshes <= GroundMeshesKept)
				return;
			std::vector<std::int32_t> held;
			for (std::size_t n = 0; n < ground.nodes.size(); ++n)
			{
				if (ground.nodes[n].mesh && !ground.nodes[n].kept && ground.nodes[n].used + 2 < ground.frame)
					held.push_back(static_cast<std::int32_t>(n));
			}
			std::ranges::sort(held, [&](std::int32_t a, std::int32_t b) {
				return ground.nodes[static_cast<std::size_t>(a)].used < ground.nodes[static_cast<std::size_t>(b)].used;
			});
			for (auto n : held)
			{
				if (ground.meshes <= GroundMeshesKept * 3 / 4)
					break;
				auto& node = ground.nodes[static_cast<std::size_t>(n)];
				Virtual<void (*)(void*, void*)>(*context, DestroyStaticMeshSlot)(*context, node.mesh);
				Virtual<void (*)(void*)>(node.drawnMaterial, MaterialReleaseSlot)(node.drawnMaterial);
				ReleaseWaters(*context, node);
				node.mesh = nullptr;
				node.drawnMaterial = nullptr;
				--ground.meshes;
			}
		}

		void Draw(unsigned long flags, const math::Vector3d& view)
		{
			auto& state = Current();
			if ((flags & ShadowDepthPass) || !state.graphics || !state.materials)
				return;
			if (state.firstDraw)
			{
				state.firstDraw = false;
				if (state.setFullbright)
					state.setFullbright(state.fullbright, 0);
			}
			RenderContext context(state.materials);
			if (!context)
				return;
			auto* c = *context;
			auto frame = engine::ClientFrame().value_or(math::Vector3d{});
			auto eye = view + frame;
			auto frustum = engine::ViewFrustum();
			std::function<bool(const partition::Bounds&)> visible = [&](const partition::Bounds& bounds) {
				return !frustum || InView(*frustum, bounds.min - frame, bounds.max - frame);
			};
			Virtual<void (*)(void*, int)>(c, MatrixModeSlot)(c, MaterialModel);
			// the sun is in the pages
			Virtual<void (*)(void*, int, int)>(c, SetIntParameterSlot)(c, SunApartParameter, 0);
			auto draw = [&](const Drawn& drawn) {
				Virtual<void (*)(void*, void*, void*)>(c, BindSlot)(c, drawn.material, nullptr);
				Virtual<void (*)(void*, void*)>(c, BindLightmapTextureSlot)(c, state.graphics->pages[drawn.page]);
				auto offset = drawn.corner - frame;
				Virtual<void (*)(void*)>(c, PushMatrixSlot)(c);
				Virtual<void (*)(void*, float, float, float)>(c, TranslateSlot)(c, static_cast<float>(offset.x), static_cast<float>(offset.y),
					static_cast<float>(offset.z));
				Virtual<void (*)(void*, int, int)>(drawn.mesh, DrawSlot)(drawn.mesh, -1, 0);
				Virtual<void (*)(void*)>(c, PopMatrixSlot)(c);
			};
			for (const auto& drawn : state.graphics->drawn)
			{
				if (!drawn.translucent && visible(drawn.bounds))
					draw(drawn);
			}
			DrawGround(state, c, frame, eye, visible);
			std::vector<PropPlacement> props;
			for (std::size_t i = 0; i < state.graphics->props.size(); ++i)
			{
				if (visible(state.graphics->propBounds[i]))
					props.push_back(state.graphics->props[i]);
			}
			if (!props.empty())
				DrawStaticProps(props, (flags & ReflectionPass) != 0);
			for (const auto& drawn : state.graphics->drawn)
			{
				if (drawn.translucent && visible(drawn.bounds))
					draw(drawn);
			}
			// water's surface, not into its own reflection or refraction
			if ((flags & WaterSurfacePass) && !(flags & (ReflectionPass | RefractionPass)))
				DrawWaters(state, c, frame, eye);
		}
	}

	std::expected<void, std::string> InstallLevelRenderer()
	{
		auto& state = Current();
		state.worldShader = !platform::HasLaunchOption(StockShadersOption);
		FindFullbright(state);
		engine::OnWorldListsDrawn(&Draw);
		return {};
	}

	void UpdateLevelRenderer()
	{
		auto& state = Current();
		auto level = level::CurrentLevel();
		if (level == state.level)
			return UpdateGround(state);
		if (!state.materials)
		{
			state.materials = Interface("materialsystem.dll", MaterialSystemVersion);
			state.hardware = Interface("materialsystem.dll", HardwareConfigVersion);
			if (!state.materials)
				return;
		}
		Release(state);
		state.level = level;
		state.sky.reset();
		state.bounce.reset();
		if (level)
			Build(state, *level);
		state.firstDraw = state.graphics != nullptr;
	}

	int CurrentHdrType()
	{
		auto& state = Current();
		if (!state.hardware)
			state.hardware = Interface("materialsystem.dll", HardwareConfigVersion);
		return HdrType(state);
	}

	std::optional<world::SkyLight> LevelSky()
	{
		return Current().sky;
	}

	std::optional<SeenWater> SeaSeenFrom(const math::Vector3d& eye)
	{
		const auto& state = Current();
		if (!state.level)
			return std::nullopt;
		const auto& level = *state.level;
		auto frame = engine::ClientFrame().value_or(math::Vector3d{});
		auto at = eye + frame;
		std::optional<SeenWater> best;
		for (std::size_t i = 0; i < level.seas.size(); ++i)
		{
			const auto& sea = level.seas[i];
			bool over = at.x >= sea.areaMin[0] && at.x <= sea.areaMax[0] && at.y >= sea.areaMin[1] && at.y <= sea.areaMax[1];
			auto ground = level.GroundHeight(at.x, at.y);
			bool inside = over && at.z >= sea.bottom && at.z <= sea.surface && (!ground || *ground < at.z);
			double dx = std::max({sea.areaMin[0] - at.x, 0.0, at.x - sea.areaMax[0]});
			double dy = std::max({sea.areaMin[1] - at.y, 0.0, at.y - sea.areaMax[1]});
			double dz = at.z - sea.surface;
			double distance = inside ? 0.0 : std::sqrt(dx * dx + dy * dy + dz * dz);
			if (best && (best->eyeIn > inside || (best->eyeIn == inside && best->distance <= distance)))
				continue;
			best = SeenWater{SeaWaterIds + static_cast<int>(i), inside, distance, sea.surface - frame.z, level.MaterialName(sea.surfaceMaterial)};
		}
		return best;
	}

	std::optional<SeenWater> SeaById(int id)
	{
		const auto& state = Current();
		auto index = static_cast<std::size_t>(id - SeaWaterIds);
		if (!state.level || id < SeaWaterIds || index >= state.level->seas.size())
			return std::nullopt;
		auto frame = engine::ClientFrame().value_or(math::Vector3d{});
		const auto& sea = state.level->seas[index];
		return SeenWater{id, false, 0.0, sea.surface - frame.z, state.level->MaterialName(sea.surfaceMaterial)};
	}

	bool BoxInSea(int id, const math::Vector3d& mins, const math::Vector3d& maxs)
	{
		const auto& state = Current();
		auto index = static_cast<std::size_t>(id - SeaWaterIds);
		if (!state.level || id < SeaWaterIds || index >= state.level->seas.size())
			return false;
		auto frame = engine::ClientFrame().value_or(math::Vector3d{});
		const auto& sea = state.level->seas[index];
		auto lo = mins + frame, hi = maxs + frame;
		return lo.x <= sea.areaMax[0] && hi.x >= sea.areaMin[0] && lo.y <= sea.areaMax[1] && hi.y >= sea.areaMin[1] && lo.z <= sea.surface &&
			hi.z >= sea.bottom;
	}

	std::vector<world::ModelLight> LevelWorldLights()
	{
		return Current().worldLights;
	}

	std::shared_ptr<const level::BounceProbes> LevelBounce()
	{
		return Current().bounce;
	}
}
