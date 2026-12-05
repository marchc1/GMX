#include "gmx/client/level_renderer.h"

#include "gmx/client/game_files.h"
#include "gmx/client/static_props.h"
#include "gmx/client/sun_shadows.h"
#include "gmx/client/world_shader.h"
#include "gmx/engine/client_view_patch.h"
#include "gmx/engine/double_queries.h"
#include "gmx/level/level.h"
#include "gmx/level/level_light.h"
#include "gmx/log.h"
#include "gmx/memory/code.h"
#include "gmx/platform/module.h"
#include "gmx/platform/process.h"
#include "gmx/world/generator.h"
#include "gmx/world/keyvalue_text.h"
#include "gmx/world/model_lighting.h"
#include "gmx/world/sky_light.h"
#include "gmx/world/studio_model.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <memory>
#include <numbers>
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
			std::vector<math::Vector3d> texels;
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

		struct Graphics
		{
			std::vector<void*> pages;
			std::vector<Drawn> drawn;
			std::vector<PropPlacement> props;
			std::vector<partition::Bounds> propBounds;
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

		/// lineartovertex: linear light to gamma 2.2, halved for overbright 2, at most 1 (BuildGammaTable)
		float LinearToVertexLight(double linear)
		{
			auto index = std::clamp(static_cast<int>(std::lround(linear * 1024.0)), 0, 4095);
			return std::min(std::pow(index / 1024.0f, 1.0f / 2.2f) * 0.5f, 1.0f);
		}

		std::byte LightmapByte(float value)
		{
			return static_cast<std::byte>(std::clamp(static_cast<int>(std::lround(value * 255.0f)), 0, 255));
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
					bits[i * 4 + 0] = LightmapByte(LinearToVertexLight(page.texels[i].x));
					bits[i * 4 + 1] = LightmapByte(LinearToVertexLight(page.texels[i].y));
					bits[i * 4 + 2] = LightmapByte(LinearToVertexLight(page.texels[i].z));
					bits[i * 4 + 3] = std::byte{255};
				}
				return bits;
			}
			bits.resize(page.texels.size() * 8);
			auto* out = reinterpret_cast<std::uint16_t*>(bits.data());
			for (std::size_t i = 0; i < page.texels.size(); ++i)
			{
				const auto& texel = page.texels[i];
				for (std::size_t c = 0; c < 3; ++c)
				{
					auto linear = static_cast<float>(texel[c]);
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
		/// material itself. Null for none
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
			if (drawn && !Virtual<bool (*)(void*)>(material, HasProxySlot)(material))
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
					page.texels.assign(static_cast<std::size_t>(page.width) * page.height, math::Vector3d{});
					x_ = y_ = rowHeight_ = 0;
				}
				auto& page = pages.back();
				for (int row = 0; row < texture.height; ++row)
				{
					for (int column = 0; column < texture.width; ++column)
						page.texels[static_cast<std::size_t>(y_ + row) * page.width + static_cast<std::size_t>(x_ + column)] =
							math::Vector3d(texture.texels[static_cast<std::size_t>(row) * texture.width + column]);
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
				page.texels.assign(static_cast<std::size_t>(width) * height, math::Vector3d{});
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

		void Build(State& state, const level::Level& level)
		{
			auto started = std::chrono::steady_clock::now();
			RenderContext context(state.materials);
			if (!context)
				return;
			int hdrType = HdrType(state);
			auto entities = world::ParseKeyValueBlocks(level.entities);
			auto sky = world::SkyLightOf(entities, hdrType != 0).value_or(world::SkyLight{});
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
			auto light = level::LightLevel(level, sky, [&](std::uint32_t model) -> const std::vector<math::Vector3f>* {
				return shapes[model] && !shapes[model]->empty() ? &*shapes[model] : nullptr;
			}, threads);
			Log::Info("map {}: lit in {:.0f} ms on {} threads", level.name,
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
					packed.pages[*directionPage].texels[static_cast<std::size_t>(found->second)] =
						math::Vector3d(level::SurfaceLight(sky, normal, 1.0));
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

			// the columns: their light textures, a texel every GroundTexel units with one on each edge
			const auto& world = level.world;
			auto n = static_cast<int>(world.samplesPerColumn);
			double texelSize = world.groundTexelSize > 0.0f ? world.groundTexelSize : 1.0;
			for (std::size_t c = 0; c < level.columns.size(); ++c)
			{
				const auto& column = level.columns[c];
				auto place = packed.Add(light.columns[c]);
				const auto& page = packed.pages[place.page];
				math::Vector3d corner{column.record.index[0] * world.tileSize, column.record.index[1] * world.tileSize, 0.0};
				auto heightAt = [&](std::int64_t i, std::int64_t j) {
					auto x = corner.x + static_cast<double>(i) * world.heightSpacing;
					auto y = corner.y + static_cast<double>(j) * world.heightSpacing;
					if (i >= 0 && j >= 0 && i < n && j < n)
						return level.SampleHeight(column, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j));
					return level.GroundHeight(x, y).value_or(level.SampleHeight(column,
						static_cast<std::uint32_t>(std::clamp<std::int64_t>(i, 0, n - 1)), static_cast<std::uint32_t>(std::clamp<std::int64_t>(j, 0, n - 1))));
				};
				// whole textures off the coordinates, so they stay small
				auto* material = WorldMaterial(state, level.MaterialName(column.record.material));
				double textureWidth = material ? std::max(1, Virtual<int (*)(void*)>(material, MappingWidthSlot)(material)) : 512.0;
				double textureHeight = material ? std::max(1, Virtual<int (*)(void*)>(material, MappingHeightSlot)(material)) : 512.0;
				double originU = std::floor(corner.x / texelSize / textureWidth) * textureWidth;
				double originV = std::floor(-corner.y / texelSize / textureHeight) * textureHeight;
				vertices.clear();
				indices.clear();
				for (int j = 0; j < n; ++j)
				{
					for (int i = 0; i < n; ++i)
					{
						Vertex out;
						auto p = level.SamplePoint(column, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j)) - corner;
						out.position = p.ToFloat();
						double dx = (heightAt(i + 1, j) - heightAt(i - 1, j)) / (2.0 * world.heightSpacing);
						double dy = (heightAt(i, j + 1) - heightAt(i, j - 1)) / (2.0 * world.heightSpacing);
						out.normal = math::Normalized(math::Vector3d{-dx, -dy, 1.0}).ToFloat();
						out.base[0] = static_cast<float>((corner.x + p.x) / texelSize - originU);
						out.base[1] = static_cast<float>(-(corner.y + p.y) / texelSize - originV);
						// texel k's centre is k GroundTexel units in
						out.lightmap[0] = static_cast<float>((place.x + p.x / level::GroundTexel + 0.5) / page.width);
						out.lightmap[1] = static_cast<float>((place.y + p.y / level::GroundTexel + 0.5) / page.height);
						auto at = static_cast<std::size_t>(j * n + i) * 3;
						out.specular = (static_cast<std::uint32_t>(column.blend[at + 2]) << 24) |
							(static_cast<std::uint32_t>(column.blend[at]) << 8) | column.blend[at + 1];
						vertices.push_back(out);
					}
				}
				for (int j = 0; j + 1 < n; ++j)
				{
					for (int i = 0; i + 1 < n; ++i)
					{
						if (level.IsHole(column, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j)))
							continue;
						auto at = [n](int a, int b) { return static_cast<std::uint16_t>(b * n + a); };
						// clockwise seen from above
						indices.insert(indices.end(), {at(i, j), at(i + 1, j + 1), at(i + 1, j), at(i, j), at(i, j + 1), at(i + 1, j + 1)});
					}
				}
				Add(state, *graphics, *context, level.MaterialName(column.record.material), vertices, indices, place.page, corner);
			}
			auto& pages = packed.pages;

			for (const auto& page : pages)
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
			}

			// the instances, a set of static props per tile at its corner
			auto sun = SunOf(sky);
			world::LightCube cube;
			auto ambient = world::OpenGroundAmbient(sky, 0.25);
			for (std::size_t face = 0; face < 6; ++face)
				cube.faces[face] = ambient[face].ToFloat();
			auto lighting = world::ModelLighting::OpenSky(cube);
			gmxbsp::Map none;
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
				if (auto made = StaticPropsOf(none, props, lighting, sun))
				{
					graphics->props.push_back({made, corner, 0});
					graphics->propBounds.push_back(level.BoundsOf(tile));
				}
			}

			Log::Info("map {}: {} meshes, {} lightmap pages and {} prop sets made in {:.0f} ms", level.name, graphics->drawn.size(),
				graphics->pages.size(), graphics->props.size(),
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

		void Draw(unsigned long flags, const math::Vector3d&)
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
			auto frustum = engine::ViewFrustum();
			auto visible = [&](const partition::Bounds& bounds) { return !frustum || InView(*frustum, bounds.min - frame, bounds.max - frame); };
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
			return;
		if (!state.materials)
		{
			state.materials = Interface("materialsystem.dll", MaterialSystemVersion);
			state.hardware = Interface("materialsystem.dll", HardwareConfigVersion);
			if (!state.materials)
				return;
		}
		Release(state);
		state.level = level;
		if (level)
			Build(state, *level);
		state.firstDraw = state.graphics != nullptr;
	}
}
