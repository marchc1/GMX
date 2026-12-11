#include "gmx/client/level_renderer.h"

#include "gmx/client/detail_objects.h"
#include "gmx/client/frame_profile.h"
#include "gmx/client/game_files.h"
#include "gmx/client/level_renderer_sites.h"
#include "gmx/client/mesh_desc.h"
#include "gmx/client/render_space.h"
#include "gmx/client/render_thread.h"
#include "gmx/client/static_props.h"
#include "gmx/client/world_effects_patch.h"
#include "gmx/client/world_overlays.h"
#include "gmx/engine/client_view_patch.h"
#include "gmx/engine/double_queries.h"
#include "gmx/level/level.h"
#include "gmx/level/level_trace.h"
#include "gmx/log.h"
#include "gmx/memory/code.h"
#include "gmx/platform/d3d9_device_patch.h"
#include "gmx/platform/module.h"
#include "gmx/platform/process.h"
#include "gmx/world/generator.h"
#include "gmx/world/model_lighting.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <execution>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <numeric>
#include <optional>
#include <stop_token>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>
#include <windows.h>
#include <d3d9.h>

namespace gmx::client
{
	namespace
	{
		// IMaterialSystem
		constexpr const char* MaterialSystemVersion = "VMaterialSystem080";
		/// The engine's depth only material (WriteZ_DX9), which writes no colour
		constexpr const char* WriteZMaterial = "engine/writez";
		/// RT_SIZE_NO_CHANGE and MATERIAL_RT_DEPTH_NONE
		constexpr int RenderTargetSizeAsGiven = 0;
		constexpr int RenderTargetNoDepth = 2;
		// IMaterialSystemHardwareConfig
		constexpr const char* HardwareConfigVersion = "MaterialSystemHardwareConfig012";
		/// The light passes' depth range: about 16 of the depth buffer's 24 bit steps nearer at the far end
		constexpr float LightPassDepth = 1.0f - 1.0f / (1 << 20);
		using mesh_desc::DrawSlot;
		using mesh_desc::LockMeshSlot;
		using mesh_desc::UnlockMeshSlot;
		/// MATERIAL_PROPERTY_NEEDS_BUMPED_LIGHTMAPS
		constexpr int NeedsBumpedLightmaps = 3;
		/// MATERIAL_SYSTEM_LIGHTMAP_PAGE_WHITE and _WHITE_BUMP, the pages the engine draws an unlit map with
		constexpr int WhitePage = -1;
		constexpr int WhiteBumpPage = -2;

		/// The interfaces' slots and CTexture's count (level_renderer_sites.h) for this build, taken once on install
		struct Layout
		{
			int findMaterialSlot = 0;
			int getRenderContextSlot = 0;
			int createTextureFromBitsSlot = 0;
			int createRenderTargetSlot = 0;
			int getHdrTypeSlot = 0;
			int beginRenderSlot = 0;
			int endRenderSlot = 0;
			int bindSlot = 0;
			int bindLightmapPageSlot = 0;
			int clearBuffersSlot = 0;
			int matrixModeSlot = 0;
			int pushMatrixSlot = 0;
			int popMatrixSlot = 0;
			int loadMatrixSlot = 0;
			int getMatrixSlot = 0;
			int translateSlot = 0;
			int createStaticMeshSlot = 0;
			int destroyStaticMeshSlot = 0;
			int bindLightmapTextureSlot = 0;
			int pushCustomClipPlaneSlot = 0;
			int popCustomClipPlaneSlot = 0;
			int enableClippingSlot = 0;
			int overrideAlphaWriteSlot = 0;
			int overrideColorWriteSlot = 0;
			int depthRangeSlot = 0;
			int getViewportSlot = 0;
			int setFlashlightModeSlot = 0;
			int setFlashlightStateExSlot = 0;
			int setScissorRectSlot = 0;
			int mappingWidthSlot = 0;
			int mappingHeightSlot = 0;
			int materialAddRefSlot = 0;
			int materialReleaseSlot = 0;
			int isTranslucentSlot = 0;
			int isAlphaTestedSlot = 0;
			int vertexFormatSlot = 0;
			int getPropertyFlagSlot = 0;
			int textureReleaseSlot = 0;
			int textureDeleteIfUnreferencedSlot = 0;
			std::ptrdiff_t textureCountOffset = 0;
		};
		Layout layout;

		/// Fills layout, or says what this build has no number for
		std::expected<void, std::string> TakeLayout()
		{
			std::string error;
			auto take = [&](auto& field, const auto& value) {
				if (auto got = value.Get())
					field = *got;
				else if (error.empty())
					error = got.error();
			};
			take(layout.findMaterialSlot, sites::FindMaterialSlot);
			take(layout.getRenderContextSlot, sites::GetRenderContextSlot);
			take(layout.createTextureFromBitsSlot, sites::CreateTextureFromBitsSlot);
			take(layout.createRenderTargetSlot, sites::CreateRenderTargetSlot);
			take(layout.getHdrTypeSlot, sites::GetHdrTypeSlot);
			take(layout.beginRenderSlot, sites::BeginRenderSlot);
			take(layout.endRenderSlot, sites::EndRenderSlot);
			take(layout.bindSlot, sites::BindSlot);
			take(layout.bindLightmapPageSlot, sites::BindLightmapPageSlot);
			take(layout.clearBuffersSlot, sites::ClearBuffersSlot);
			take(layout.matrixModeSlot, sites::MatrixModeSlot);
			take(layout.pushMatrixSlot, sites::PushMatrixSlot);
			take(layout.popMatrixSlot, sites::PopMatrixSlot);
			take(layout.loadMatrixSlot, sites::LoadMatrixSlot);
			take(layout.getMatrixSlot, sites::GetMatrixSlot);
			take(layout.translateSlot, sites::TranslateSlot);
			take(layout.createStaticMeshSlot, sites::CreateStaticMeshSlot);
			take(layout.destroyStaticMeshSlot, sites::DestroyStaticMeshSlot);
			take(layout.bindLightmapTextureSlot, sites::BindLightmapTextureSlot);
			take(layout.pushCustomClipPlaneSlot, sites::PushCustomClipPlaneSlot);
			take(layout.popCustomClipPlaneSlot, sites::PopCustomClipPlaneSlot);
			take(layout.enableClippingSlot, sites::EnableClippingSlot);
			take(layout.overrideAlphaWriteSlot, sites::OverrideAlphaWriteSlot);
			take(layout.overrideColorWriteSlot, sites::OverrideColorWriteSlot);
			take(layout.depthRangeSlot, sites::DepthRangeSlot);
			take(layout.getViewportSlot, sites::GetViewportSlot);
			take(layout.setFlashlightModeSlot, sites::SetFlashlightModeSlot);
			take(layout.setFlashlightStateExSlot, sites::SetFlashlightStateExSlot);
			take(layout.setScissorRectSlot, sites::SetScissorRectSlot);
			take(layout.mappingWidthSlot, sites::MappingWidthSlot);
			take(layout.mappingHeightSlot, sites::MappingHeightSlot);
			take(layout.materialAddRefSlot, sites::MaterialAddRefSlot);
			take(layout.materialReleaseSlot, sites::MaterialReleaseSlot);
			take(layout.isTranslucentSlot, sites::IsTranslucentSlot);
			take(layout.isAlphaTestedSlot, sites::IsAlphaTestedSlot);
			take(layout.vertexFormatSlot, sites::VertexFormatSlot);
			take(layout.getPropertyFlagSlot, sites::GetPropertyFlagSlot);
			take(layout.textureReleaseSlot, sites::TextureReleaseSlot);
			take(layout.textureDeleteIfUnreferencedSlot, sites::TextureDeleteIfUnreferencedSlot);
			take(layout.textureCountOffset, sites::TextureCountOffset);
			if (!error.empty())
				return std::unexpected(error);
			return {};
		}

		constexpr int MaterialModel = 10;
		constexpr int MaterialProjection = 1;
		/// View depth the main view's is split at: GMX's world past it is drawn first, with the near plane there, then the
		/// depth buffer is cleared and what's nearer drawn as the engine projects it. Its 24 bits are then about 0.3 units apart
		/// at the split with a near plane of 3, and 0.6 units 200,000 units away.
		/// What's past it then goes in the depth buffer again as the engine projects it, depth only, so the engine's own
		/// entities out there are hidden behind it
		constexpr double DepthSplit = 4096.0;

		/// Rows, for column vectors
		struct ViewMatrix
		{
			float m[4][4];

			bool operator==(const ViewMatrix&) const = default;
		};
		/// VERTEX_FORMAT_COMPRESSED, which WorldStaticMeshCreate clears
		constexpr std::uint64_t CompressedVertices = 0x400;
		constexpr std::uint64_t VertexPosition = 0x1;
		constexpr std::uint64_t VertexNormal = 0x2;
		/// VERTEX_TANGENT_S and VERTEX_TANGENT_T
		constexpr std::uint64_t VertexTangents = 0x30;
		/// DRAWWORLDLISTS_DRAW_SHADOWDEPTH and DRAWWORLDLISTS_DRAW_REFLECTION
		constexpr unsigned long ShadowDepthPass = 0x40;
		constexpr unsigned long ReflectionPass = 0x100;
		/// DRAWWORLDLISTS_DRAW_STRICTLYABOVEWATER and _STRICTLYUNDERWATER
		constexpr unsigned long AboveWater = 0x1;
		constexpr unsigned long UnderWater = 0x2;
		/// DRAWWORLDLISTS_DRAW_WATERSURFACE and DRAWWORLDLISTS_DRAW_REFRACTION
		constexpr unsigned long WaterSurfacePass = 0x8;
		constexpr unsigned long RefractionPass = 0x80;
		// ImageFormat
		constexpr int Rgba8888 = 0;
		constexpr int Bgra8888 = 12;
		constexpr int Dxt1 = 13;
		constexpr int Rgba16161616F = 24;
		constexpr int Rgba16161616 = 25;
		// TEXTUREFLAGS: clamped, no mips or LOD, and sRGB for LDR as the engine's own pages
		constexpr int TextureFlags = 0x4 | 0x8 | 0x100 | 0x200;
		constexpr int SrgbFlag = 0x40;
		/// TEXTUREFLAGS_SINGLECOPY: without it CTexture::AllocateShaderAPITextures gives a texture made from bits 6 copies
		/// (materialsystem.dll 0x18003baac in 2026.12.03)
		constexpr int SingleCopyFlag = 0x40000;
		/// Lightmap pages' size, or a lightmap's when it's bigger
		constexpr int PageSize = 4096;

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
				: context_(Virtual<void* (*)(void*)>(materials, layout.getRenderContextSlot)(materials))
			{
				if (context_)
					Virtual<void (*)(void*)>(context_, layout.beginRenderSlot)(context_);
			}
			~RenderContext()
			{
				if (context_)
					Virtual<void (*)(void*)>(context_, layout.endRenderSlot)(context_);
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
			/// A bumped lightmap's: one of its four maps' width on its page, as the engine's third texture coordinate
			float lightmapOffset = 0.0f;
			std::uint32_t color = 0xffffffff;
			/// The engine's vertex specular: a four-way blend material's weights
			std::uint32_t specular = 0;
		};

		/// No page: drawn with the engine's white page
		constexpr int NoPage = -1;
		constexpr std::uint32_t NoNode = 0xFFFFFFFFu;

		/// Linear light, as luxels hold it: r, g and b times 2^exponent, over 255
		struct Page
		{
			int width = 0;
			int height = 0;
			std::vector<math::Vector3f> texels;
		};

		/// One of the map's meshes in a Drawn: MESHES, or LOD_MESHES for a lod one, from the Drawn's corner, and where its
		/// light is on the Drawn's page
		struct DrawnPiece
		{
			std::uint32_t mesh = 0;
			bool lod = false;
			bool lit = false;
			math::Vector3f offset;
			int lightX = 0;
			int lightY = 0;
			int mapWidth = 0;
		};

		/// The map's meshes of a material and page merged, made into a static mesh when it's first drawn and let go again
		/// once it hasn't been for a while
		struct Drawn
		{
			void* mesh = nullptr;
			void* material = nullptr;
			int page = NoPage;
			bool translucent = false;
			math::Vector3d corner;
			/// In the world
			partition::Bounds bounds;
			/// With a LOD tree: the node it's drawn for, as its own simplified meshes (lod) or its tiles' (a level 1 node's)
			std::uint32_t node = NoNode;
			bool lod = false;
			std::uint32_t triangles = 0;
			std::uint32_t vertices = 0;
			std::vector<DrawnPiece> pieces;
			/// Its material's vertices have tangents
			bool tangents = false;
			/// Its mesh couldn't be made
			mutable bool failed = false;
			/// Prepared, waiting in Graphics::prepared
			mutable bool preparing = false;
			/// The frames it was last drawn and last asked for
			mutable std::uint64_t used = 0;
			mutable std::uint64_t wanted = 0;
		};

		/// A Drawn's vertices and indices, ready to be made into its mesh
		struct PreparedDrawn
		{
			std::uint32_t index = 0;
			std::vector<Vertex> vertices;
			std::vector<std::uint16_t> indices;
		};

		struct Graphics;

		/// Prepares the Drawn asked for on its own thread, in the order asked, a few ahead of the main thread at most
		class DrawnWorker
		{
		public:
			DrawnWorker(std::shared_ptr<const level::Level> level, const Graphics& graphics);
			DrawnWorker(const DrawnWorker&) = delete;
			DrawnWorker& operator=(const DrawnWorker&) = delete;

			/// The Drawn wanted now, the first most. Those not started yet are dropped for them
			void Want(const std::vector<std::uint32_t>& order);
			/// What's been prepared since the last take
			std::vector<PreparedDrawn> Take();

		private:
			void Run(std::stop_token stop);

			static constexpr std::size_t Ahead = 4;
			std::shared_ptr<const level::Level> level_;
			const Graphics& graphics_;
			std::mutex mutex_;
			std::condition_variable_any wake_;
			/// Reversed: the next at the back
			std::vector<std::uint32_t> queue_;
			std::vector<PreparedDrawn> done_;
			std::uint32_t current_ = NoNode;
			std::jthread thread_;
		};

		/// A LOD node's draws (level::Level::lodNodes): its own, and a level 1 node's tiles', and its bounds in the world with
		/// its children's
		struct LodDraw
		{
			std::vector<std::uint32_t> own;
			std::vector<std::uint32_t> detail;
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
			/// Its light block's page and place on it, the world units between its luxels, and a bumped block's map width
			int lightPage = NoPage;
			double lightX = 0.0;
			double lightY = 0.0;
			double lightSpacing = 1.0;
			int mapWidth = 0;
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
			/// Drawn asked for this frame, without meshes, and the vertices of those with
			mutable std::vector<std::uint32_t> drawnRequests;
			std::size_t drawnVertices = 0;
			int drawnFrames = 0;
			/// Prepared, waiting for the main thread
			std::vector<PreparedDrawn> prepared;
			/// The main view's eye, in the world
			math::Vector3d eye;
			/// By LOD node, empty without a tree
			std::vector<LodDraw> lod;
			std::vector<PropPlacement> props;
			std::vector<partition::Bounds> propBounds;
			/// Each of the map's meshes, as drawn merged, for how near the view is to them
			std::vector<partition::Bounds> meshBounds;
			std::shared_ptr<const PropField> field;
			Ground ground;
			level::LightLayout light;
			/// Last: it reads the rest until it's gone
			std::unique_ptr<DrawnWorker> worker;
		};

		/// ConVar::SetValue(int)
		using SetIntValueFn = void (*)(void* convar, int value);

		/// A sea's surface over a square in the world
		struct SeaArea
		{
			double x0 = 0.0;
			double y0 = 0.0;
			double x1 = 0.0;
			double y1 = 0.0;
			double surface = 0.0;
		};

		/// Squares SeaNearView gives at most
		constexpr std::size_t SeaAreasKept = 64;

		struct State
		{
			/// mat_fullbright and its SetValue(int), as the engine sets it for an unlit level
			void* fullbright = nullptr;
			SetIntValueFn setFullbright = nullptr;
			/// A level with baked light hasn't been drawn yet
			bool firstDraw = false;
			void* materials = nullptr;
			void* hardware = nullptr;
			std::shared_ptr<const level::Level> level;
			std::unique_ptr<Graphics> graphics;
			int uploads = 0;
			/// Pages let go of, deleted once nothing else holds them: the render context keeps the one it bound last
			std::vector<void*> releasedPages;
			/// The device's resets when the graphics were made
			int resets = 0;
			/// The view whose depth was last split, by its frame, eye and projection: its later world lists are drawn
			/// nearer than the split only
			std::uint64_t splitFrame = 0;
			math::Vector3d splitEye;
			ViewMatrix splitProjection{};
			std::optional<ViewClearance> view;
			/// The seas' surfaces in or near that view (SeaNearView), from where (in the world) and in which ground frame.
			/// Unknown without the view's frustum
			struct SeaSight
			{
				math::Vector3d eye;
				std::uint64_t frame = 0;
				bool known = false;
				std::vector<SeaArea> areas;
			};
			std::optional<SeaSight> seaSight;
			/// WriteZMaterial, kept from the first
			void* writeZ = nullptr;
			/// The dynamic lights' texture, kept from the first
			void* cookie = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		int HdrType(const State& state)
		{
			return state.hardware ? Virtual<int (*)(void*)>(state.hardware, layout.getHdrTypeSlot)(state.hardware) : 0;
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

		/// The page as the engine fills its own: LDR through lineartolightmap (blue first), HDR integer scaled by 1/16, HDR
		/// float as it is
		std::vector<std::byte> PageBits(const Page& page, int hdrType, int& format)
		{
			std::vector<std::byte> bits;
			// a row of the page at a time, the rows on all threads
			std::vector<int> rows(static_cast<std::size_t>(page.height));
			std::iota(rows.begin(), rows.end(), 0);
			auto width = static_cast<std::size_t>(page.width);
			if (hdrType == 0)
			{
				format = Bgra8888;
				bits.resize(page.texels.size() * 4);
				std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int row) {
					for (std::size_t i = row * width; i < (row + 1) * width; ++i)
					{
						bits[i * 4 + 0] = LinearToLightmapByte(page.texels[i].z);
						bits[i * 4 + 1] = LinearToLightmapByte(page.texels[i].y);
						bits[i * 4 + 2] = LinearToLightmapByte(page.texels[i].x);
						bits[i * 4 + 3] = std::byte{255};
					}
				});
				return bits;
			}
			bits.resize(page.texels.size() * 8);
			auto* out = reinterpret_cast<std::uint16_t*>(bits.data());
			std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int row) {
				for (std::size_t i = row * width; i < (row + 1) * width; ++i)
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
			});
			format = hdrType == 1 ? Rgba16161616 : Rgba16161616F;
			return bits;
		}

		/// DXT1 blocks of BGRA bits, width and height multiples of 4: each 4x4 block's two end colours along the line its texels
		/// spread most along, and each texel the nearest of the four colours from one to the other
		std::vector<std::byte> Dxt1Of(const std::vector<std::byte>& bgra, int width, int height)
		{
			int across = width / 4;
			std::vector<std::byte> out(static_cast<std::size_t>(across) * (height / 4) * 8);
			std::vector<int> blockRows(static_cast<std::size_t>(height / 4));
			std::iota(blockRows.begin(), blockRows.end(), 0);
			auto pack = [](const std::array<float, 3>& c) {
				auto q = [](float v, int top) { return static_cast<unsigned>(std::lround(std::clamp(v, 0.0f, 255.0f) * top / 255.0f)); };
				return static_cast<std::uint16_t>((q(c[0], 31) << 11) | (q(c[1], 63) << 5) | q(c[2], 31));
			};
			auto unpack = [](std::uint16_t c) {
				unsigned r = c >> 11, g = (c >> 5) & 63, b = c & 31;
				return std::array<float, 3>{static_cast<float>((r << 3) | (r >> 2)), static_cast<float>((g << 2) | (g >> 4)),
					static_cast<float>((b << 3) | (b >> 2))};
			};
			std::for_each(std::execution::par, blockRows.begin(), blockRows.end(), [&](int by) {
				for (int bx = 0; bx < across; ++bx)
				{
					// r, g, b
					std::array<std::array<float, 3>, 16> texels;
					std::array<float, 3> mean{};
					for (int t = 0; t < 16; ++t)
					{
						const auto* at = &bgra[(static_cast<std::size_t>(by * 4 + t / 4) * width + static_cast<std::size_t>(bx * 4 + t % 4)) * 4];
						texels[t] = {static_cast<float>(at[2]), static_cast<float>(at[1]), static_cast<float>(at[0])};
						for (int c = 0; c < 3; ++c)
							mean[c] += texels[t][c] / 16.0f;
					}
					float covariance[3][3]{};
					for (const auto& texel : texels)
					{
						for (int i = 0; i < 3; ++i)
							for (int j = 0; j < 3; ++j)
								covariance[i][j] += (texel[i] - mean[i]) * (texel[j] - mean[j]);
					}
					std::array<float, 3> axis{1.0f, 1.0f, 1.0f};
					for (int iteration = 0; iteration < 8; ++iteration)
					{
						std::array<float, 3> next{};
						for (int i = 0; i < 3; ++i)
							for (int j = 0; j < 3; ++j)
								next[i] += covariance[i][j] * axis[j];
						float length = std::sqrt(next[0] * next[0] + next[1] * next[1] + next[2] * next[2]);
						if (length < 1e-6f)
							break;
						for (int i = 0; i < 3; ++i)
							axis[i] = next[i] / length;
					}
					float low = 0.0f, high = 0.0f;
					for (const auto& texel : texels)
					{
						float along = (texel[0] - mean[0]) * axis[0] + (texel[1] - mean[1]) * axis[1] + (texel[2] - mean[2]) * axis[2];
						low = std::min(low, along);
						high = std::max(high, along);
					}
					std::array<float, 3> end0, end1;
					for (int c = 0; c < 3; ++c)
					{
						end0[c] = mean[c] + axis[c] * high;
						end1[c] = mean[c] + axis[c] * low;
					}
					auto c0 = pack(end0), c1 = pack(end1);
					// four colours need the first end above the second
					if (c0 < c1)
						std::swap(c0, c1);
					std::uint32_t indices = 0;
					if (c0 != c1)
					{
						auto p0 = unpack(c0), p1 = unpack(c1);
						std::array<std::array<float, 3>, 4> palette{p0, p1, {}, {}};
						for (int c = 0; c < 3; ++c)
						{
							palette[2][c] = (2.0f * p0[c] + p1[c]) / 3.0f;
							palette[3][c] = (p0[c] + 2.0f * p1[c]) / 3.0f;
						}
						for (int t = 0; t < 16; ++t)
						{
							int best = 0;
							float bestDistance = 1e30f;
							for (int k = 0; k < 4; ++k)
							{
								float d = 0.0f;
								for (int c = 0; c < 3; ++c)
									d += (texels[t][c] - palette[k][c]) * (texels[t][c] - palette[k][c]);
								if (d < bestDistance)
								{
									bestDistance = d;
									best = k;
								}
							}
							indices |= static_cast<std::uint32_t>(best) << (t * 2);
						}
					}
					auto* block = &out[(static_cast<std::size_t>(by) * across + bx) * 8];
					std::memcpy(block, &c0, 2);
					std::memcpy(block + 2, &c1, 2);
					std::memcpy(block + 4, &indices, 4);
				}
			});
			return out;
		}

		/// LDR lightmap pages as DXT1, an eighth of the memory, unless -gmx_lightmap_rgba: uncompressed, a big map's pages outgrow
		/// DXVK's share of video memory, and are read across PCIe every frame
		bool DxtPages()
		{
			static const bool on = !platform::HasLaunchOption("-gmx_lightmap_rgba");
			return on;
		}

		/// The D3D format a page's ImageFormat is drawn from
		D3DFORMAT DeviceFormatOf(int format)
		{
			return format == Bgra8888 ? D3DFMT_A8R8G8B8 : format == Rgba16161616F ? D3DFMT_A16B16G16R16F : D3DFMT_A16B16G16R16;
		}

		/// A lightmap page texture with PageBits' bits, with a reference held. Null if it can't be made.
		/// A render target, which the material system keeps nothing more of than the device's texture, the bits copied into it
		/// on the render thread. Made from the bits the material system copies where the device's texture isn't seen
		void* MakePage(State& state, const Page& page, std::vector<std::byte>& bits, int format, int hdrType)
		{
			platform::DeviceMemoryTag tag("lightmap pages");
			// every page its own name: one of the same name is found instead of made
			auto name = std::format("gmx/level_lightmaps/{}", state.uploads++);
			void* texture = nullptr;
			IDirect3DTexture9* made = nullptr;
			// a render target can't be compressed
			if (format != Dxt1)
			{
				platform::WatchTexturesMade(
					[&] {
						texture = Virtual<void* (*)(void*, const char*, int, int, int, int, int, unsigned, unsigned)>(state.materials, layout.createRenderTargetSlot)(
							state.materials, name.c_str(), page.width, page.height, RenderTargetSizeAsGiven, format, RenderTargetNoDepth, TextureFlags, 0);
					},
					[&](void* seen) {
						if (!made)
							made = static_cast<IDirect3DTexture9*>(seen);
					});
			}
			D3DSURFACE_DESC desc{};
			auto deviceFormat = DeviceFormatOf(format);
			if (texture && made && SUCCEEDED(made->GetLevelDesc(0, &desc)) && desc.Width == static_cast<UINT>(page.width) &&
				desc.Height == static_cast<UINT>(page.height) && desc.Format == deviceFormat)
			{
				// it comes with a reference
				made->AddRef();
				auto rowBytes = bits.size() / static_cast<std::size_t>(page.height);
				OnRenderThread([made, bits = std::move(bits), rowBytes, width = desc.Width, height = desc.Height, deviceFormat](IDirect3DDevice9& device) {
					IDirect3DSurface9* staging = nullptr;
					if (SUCCEEDED(device.CreateOffscreenPlainSurface(width, height, deviceFormat, D3DPOOL_SYSTEMMEM, &staging, nullptr)))
					{
						D3DLOCKED_RECT rect{};
						if (SUCCEEDED(staging->LockRect(&rect, nullptr, 0)))
						{
							for (UINT row = 0; row < height; ++row)
								std::memcpy(static_cast<std::byte*>(rect.pBits) + static_cast<std::size_t>(row) * static_cast<std::size_t>(rect.Pitch),
									bits.data() + row * rowBytes, rowBytes);
							staging->UnlockRect();
							IDirect3DSurface9* target = nullptr;
							if (SUCCEEDED(made->GetSurfaceLevel(0, &target)))
							{
								device.UpdateSurface(staging, nullptr, target, nullptr);
								target->Release();
							}
						}
						staging->Release();
					}
					made->Release();
				});
				return texture;
			}
			if (texture && format != Dxt1)
			{
				Log::Warning("lightmap page {}: its render target's texture wasn't seen made, the material system keeps a copy of it", name);
				// the render target goes: kept, it holds a page's worth of video memory beside the copy
				Virtual<void (*)(void*)>(texture, layout.textureReleaseSlot)(texture);
				state.releasedPages.push_back(texture);
			}
			if (format == Bgra8888)
			{
				for (std::size_t i = 0; i + 3 < bits.size(); i += 4)
					std::swap(bits[i], bits[i + 2]);
				format = Rgba8888;
			}
			name += "_bits";
			int flags = TextureFlags | SingleCopyFlag | (hdrType == 0 ? SrgbFlag : 0);
			texture = Virtual<void* (*)(void*, const char*, const char*, int, int, int, int, int, std::byte*, int)>(state.materials,
				layout.createTextureFromBitsSlot)(state.materials, name.c_str(), "Lightmaps", page.width, page.height, 1, format,
				static_cast<int>(bits.size()), bits.data(), flags);
			// it comes with a reference too
			return texture;
		}

		/// A material a mesh is drawn with, without a reference held. Null for none
		void* WorldMaterial(State& state, const std::string& name)
		{
			return Virtual<void* (*)(void*, const char*, const char*, bool, const char*)>(state.materials, layout.findMaterialSlot)(state.materials,
				name.c_str(), "World textures", true, nullptr);
		}

		/// The white page the engine draws a material with on an unlit map
		int WhitePageOf(void* material)
		{
			return Virtual<bool (*)(void*, int)>(material, layout.getPropertyFlagSlot)(material, NeedsBumpedLightmaps) ? WhiteBumpPage : WhitePage;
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
			float width = static_cast<float>(std::max(1, Virtual<int (*)(void*)>(material, layout.mappingWidthSlot)(material)));
			float height = static_cast<float>(std::max(1, Virtual<int (*)(void*)>(material, layout.mappingHeightSlot)(material)));
			// with normals whether the material needs them or not, as the engine makes the world's: lit by a flashlight
			// it does
			auto format = (Virtual<std::uint64_t (*)(void*)>(material, layout.vertexFormatSlot)(material) & ~CompressedVertices) | VertexNormal;
			if (!(format & VertexPosition))
				return nullptr;
			auto* mesh = Virtual<void* (*)(void*, std::uint64_t, const char*, void*)>(context, layout.createStaticMeshSlot)(context, format,
				"World Verts", material);
			if (!mesh)
				return nullptr;
			auto vertexCount = static_cast<int>(vertices.size());
			auto indexCount = static_cast<int>(indices.size());
			alignas(16) std::byte desc[mesh_desc::Size]{};
			Virtual<void (*)(void*, int, int, void*)>(mesh, LockMeshSlot)(mesh, vertexCount, indexCount, desc);
			for (int v = 0; v < vertexCount; ++v)
			{
				const auto& vertex = vertices[static_cast<std::size_t>(v)];
				if (auto* at = mesh_desc::Attribute(desc, mesh_desc::PositionSize, mesh_desc::Position, v))
					std::memcpy(at, &vertex.position, sizeof(vertex.position));
				if (auto* at = mesh_desc::Attribute(desc, mesh_desc::NormalSize, mesh_desc::Normal, v))
					std::memcpy(at, &vertex.normal, sizeof(vertex.normal));
				if (auto* at = mesh_desc::Attribute(desc, mesh_desc::ColorSize, mesh_desc::Color, v))
					std::memcpy(at, &vertex.color, sizeof(vertex.color));
				if (auto* at = mesh_desc::Attribute(desc, mesh_desc::SpecularSize, mesh_desc::Specular, v))
					std::memcpy(at, &vertex.specular, sizeof(vertex.specular));
				float base[2] = {vertex.base[0] / width, vertex.base[1] / height};
				float bump[2] = {vertex.lightmapOffset, 0.0f};
				const float* coords[3] = {base, vertex.lightmap, bump};
				for (int i = 0; i < 3; ++i)
				{
					if (auto* at = mesh_desc::TexCoordAt(desc, i, v))
						std::memcpy(at, coords[i], sizeof(float) * 2);
				}
				if (auto* at = mesh_desc::Attribute(desc, mesh_desc::TangentSSize, mesh_desc::TangentS, v))
					std::memcpy(at, &vertex.tangentS, sizeof(vertex.tangentS));
				if (auto* at = mesh_desc::Attribute(desc, mesh_desc::TangentTSize, mesh_desc::TangentT, v))
					std::memcpy(at, &vertex.tangentT, sizeof(vertex.tangentT));
			}
			mesh_desc::WriteIndices(desc, indices.data(), indexCount);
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
					Virtual<void (*)(void*, void*)>(context, layout.destroyStaticMeshSlot)(context, water.mesh);
				Virtual<void (*)(void*)>(water.material, layout.materialReleaseSlot)(water.material);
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
					Virtual<void (*)(void*, void*)>(*context, layout.destroyStaticMeshSlot)(*context, drawn.mesh);
				Virtual<void (*)(void*)>(drawn.material, layout.materialReleaseSlot)(drawn.material);
			}
			for (auto& node : state.graphics->ground.nodes)
			{
				if (node.mesh && context)
					Virtual<void (*)(void*, void*)>(*context, layout.destroyStaticMeshSlot)(*context, node.mesh);
				if (node.drawnMaterial)
					Virtual<void (*)(void*)>(node.drawnMaterial, layout.materialReleaseSlot)(node.drawnMaterial);
				ReleaseWaters(context ? *context : nullptr, node);
			}
			for (auto* page : state.graphics->pages)
			{
				Virtual<void (*)(void*)>(page, layout.textureReleaseSlot)(page);
				state.releasedPages.push_back(page);
			}
			state.graphics.reset();
		}


		/// A map mesh's vertices and indices as drawn, its light where piece says on a page that size
		void ConvertMesh(const level::Level& level, const gmxmap::Mesh& mesh, const DrawnPiece& piece, std::pair<int, int> pageSize,
			std::vector<Vertex>& vertices, std::vector<std::uint16_t>& indices)
		{
			vertices.clear();
			indices.clear();
			for (std::uint32_t v = 0; v < mesh.vertexCount; ++v)
			{
				const auto& in = level.vertices[mesh.vertexFirst + v];
				Vertex out;
				out.position = {in.position[0], in.position[1], in.position[2]};
				float nx = 0, ny = 0, nz = 0;
				gmxmap::UnpackNormal(in.normal, nx, ny, nz);
				out.normal = math::Normalized(math::Vector3d{nx, ny, nz}).ToFloat();
				out.base[0] = in.uv[0];
				out.base[1] = in.uv[1];
				out.color = in.colour;
				out.specular = in.blend;
				if (piece.lit)
				{
					out.lightmap[0] = (static_cast<float>(piece.lightX) + in.luxel[0]) / static_cast<float>(pageSize.first);
					out.lightmap[1] = (static_cast<float>(piece.lightY) + in.luxel[1]) / static_cast<float>(pageSize.second);
					out.lightmapOffset = static_cast<float>(piece.mapWidth) / static_cast<float>(pageSize.first);
				}
				vertices.push_back(out);
			}
			for (std::uint32_t i = 0; i < mesh.indexCount; ++i)
				indices.push_back(static_cast<std::uint16_t>(level.indices[mesh.indexFirst + i]));
		}

		const gmxmap::Mesh& MeshOf(const level::Level& level, const DrawnPiece& piece)
		{
			return piece.lod ? level.lodMeshes[piece.mesh] : level.meshes[piece.mesh];
		}

		/// Its pieces' vertices and indices as drawn. Any thread
		PreparedDrawn Prepare(const level::Level& level, const Graphics& graphics, std::uint32_t index)
		{
			const auto& drawn = graphics.drawn[index];
			auto pageSize = drawn.page >= 0 ? graphics.pageSizes[static_cast<std::size_t>(drawn.page)] : std::pair{1, 1};
			PreparedDrawn out{index};
			std::vector<Vertex> part;
			std::vector<std::uint16_t> partIndices;
			out.vertices.reserve(drawn.vertices);
			out.indices.reserve(static_cast<std::size_t>(drawn.triangles) * 3);
			for (const auto& piece : drawn.pieces)
			{
				ConvertMesh(level, MeshOf(level, piece), piece, pageSize, part, partIndices);
				if (drawn.tangents)
					Tangents(part, partIndices);
				auto first = static_cast<std::uint16_t>(out.vertices.size());
				for (auto vertex : part)
				{
					vertex.position = {vertex.position.x + piece.offset.x, vertex.position.y + piece.offset.y, vertex.position.z + piece.offset.z};
					out.vertices.push_back(vertex);
				}
				for (auto i : partIndices)
					out.indices.push_back(static_cast<std::uint16_t>(first + i));
			}
			return out;
		}

		DrawnWorker::DrawnWorker(std::shared_ptr<const level::Level> level, const Graphics& graphics)
			: level_(std::move(level)), graphics_(graphics), thread_([this](std::stop_token stop) { Run(stop); })
		{
		}

		void DrawnWorker::Want(const std::vector<std::uint32_t>& order)
		{
			{
				std::scoped_lock lock(mutex_);
				queue_.assign(order.rbegin(), order.rend());
				std::erase(queue_, current_);
			}
			wake_.notify_one();
		}

		std::vector<PreparedDrawn> DrawnWorker::Take()
		{
			std::vector<PreparedDrawn> taken;
			{
				std::scoped_lock lock(mutex_);
				taken.swap(done_);
			}
			wake_.notify_one();
			return taken;
		}

		void DrawnWorker::Run(std::stop_token stop)
		{
			std::unique_lock lock(mutex_);
			while (!stop.stop_requested())
			{
				if (queue_.empty() || done_.size() >= Ahead)
				{
					wake_.wait(lock, stop, [&] { return !queue_.empty() && done_.size() < Ahead; });
					continue;
				}
				current_ = queue_.back();
				queue_.pop_back();
				lock.unlock();
				auto prepared = Prepare(*level_, graphics_, current_);
				lock.lock();
				current_ = NoNode;
				done_.push_back(std::move(prepared));
			}
		}

		/// Its static mesh from what was prepared. Main thread
		void MakeDrawnMesh(Graphics& graphics, void* context, const PreparedDrawn& prepared)
		{
			auto& drawn = graphics.drawn[prepared.index];
			drawn.preparing = false;
			if (drawn.mesh)
				return;
			platform::DeviceMemoryTag tag(drawn.lod ? "LOD meshes" : "tile meshes");
			drawn.mesh = MakeMesh(context, drawn.material, prepared.vertices, prepared.indices);
			if (!drawn.mesh)
			{
				drawn.failed = true;
				return;
			}
			graphics.drawnVertices += drawn.vertices;
			// asked for this frame or the last: not one to let go yet
			drawn.used = drawn.wanted;
		}

		/// Whether it has a mesh to draw. One without is asked for
		bool DrawnReady(const Graphics& graphics, const Drawn& drawn)
		{
			if (drawn.mesh)
			{
				drawn.used = graphics.ground.frame;
				return true;
			}
			if (!drawn.failed && drawn.wanted != graphics.ground.frame)
			{
				drawn.wanted = graphics.ground.frame;
				graphics.drawnRequests.push_back(static_cast<std::uint32_t>(&drawn - graphics.drawn.data()));
			}
			return false;
		}

		/// A square's planned Drawn so far, its pieces from corner
		struct Planned
		{
			math::Vector3d corner;
			std::vector<DrawnPiece> pieces;
			std::uint32_t vertices = 0;
			std::uint32_t indices = 0;
			partition::Bounds bounds = Empty;
		};

		void Add(Graphics& graphics, void* material, Planned& planned, int page, std::uint32_t node = NoNode, bool lod = false)
		{
			if (planned.pieces.empty())
				return;
			Virtual<void (*)(void*)>(material, layout.materialAddRefSlot)(material);
			Drawn drawn{nullptr, material, page, Virtual<bool (*)(void*)>(material, layout.isTranslucentSlot)(material), planned.corner, planned.bounds,
				node, lod, planned.indices / 3, planned.vertices, std::move(planned.pieces),
				(Virtual<std::uint64_t (*)(void*)>(material, layout.vertexFormatSlot)(material) & VertexTangents) != 0};
			graphics.drawn.push_back(std::move(drawn));
			planned.pieces.clear();
			planned.vertices = planned.indices = 0;
			planned.bounds = Empty;
		}

		/// Light textures laid out on pages, each copied where it's placed: as low on the page as it fits along the tops of
		/// those placed before, the leftmost of those spots. A page is handed to filled once nothing more goes on it: when
		/// the next one starts, and the last at Finish
		class Pages
		{
		public:
			std::vector<Page> pages;
			std::function<void(Page&)> filled;
			/// Each map placed in whole blocks of this many texels a side, its edges repeated out to them: 4 for DXT pages,
			/// whose blocks would otherwise mix the light of unrelated charts
			int align = 1;

			struct Place
			{
				std::size_t page = 0;
				int x = 0;
				int y = 0;
				/// From one of its maps to the next on the page
				int mapWidth = 0;
			};

			/// texture holds maps side by side, each as wide
			Place Add(const Page& texture, int maps = 1)
			{
				int mapWidth = texture.width / maps;
				int stride = RoundUp(mapWidth), width = stride * maps, height = RoundUp(texture.height);
				auto spot = pages.empty() ? std::nullopt : Lowest(width, height);
				if (!spot)
				{
					if (!pages.empty() && filled)
						filled(pages.back());
					auto& page = pages.emplace_back();
					page.width = std::max(PageSize, width);
					page.height = std::max(PageSize, height);
					page.texels.assign(static_cast<std::size_t>(page.width) * page.height, math::Vector3f{});
					skyline_ = {{0, 0, page.width}};
					spot = Lowest(width, height);
				}
				auto& page = pages.back();
				for (int row = 0; row < height; ++row)
				{
					int from = std::min(row, texture.height - 1);
					for (int column = 0; column < width; ++column)
					{
						int map = column / stride;
						int x = map * mapWidth + std::min(column - map * stride, mapWidth - 1);
						page.texels[static_cast<std::size_t>(spot->y + row) * page.width + static_cast<std::size_t>(spot->x + column)] =
							texture.texels[static_cast<std::size_t>(from) * texture.width + x];
					}
				}
				Raise(spot->x, width, spot->y + height);
				return {pages.size() - 1, spot->x, spot->y, stride};
			}

			void Finish()
			{
				if (!pages.empty() && filled)
					filled(pages.back());
			}

		private:
			int RoundUp(int size) const { return (size + align - 1) / align * align; }

			/// A stretch of the page's width and how high it's filled there, left to right, covering the page
			struct Segment
			{
				int x = 0;
				int y = 0;
				int width = 0;
			};
			std::vector<Segment> skyline_;

			struct Spot
			{
				int x = 0;
				int y = 0;
			};

			/// The lowest spot on the last page a texture fits, the leftmost of those
			std::optional<Spot> Lowest(int width, int height) const
			{
				const auto& page = pages.back();
				std::optional<Spot> best;
				for (std::size_t first = 0; first < skyline_.size(); ++first)
				{
					int x = skyline_[first].x;
					if (x + width > page.width)
						break;
					int y = 0;
					for (std::size_t i = first; i < skyline_.size() && skyline_[i].x < x + width; ++i)
						y = std::max(y, skyline_[i].y);
					if (y + height <= page.height && (!best || y < best->y))
						best = Spot{x, y};
				}
				return best;
			}

			/// The skyline with x to x + width filled to top
			void Raise(int x, int width, int top)
			{
				std::vector<Segment> next;
				next.reserve(skyline_.size() + 2);
				for (const auto& segment : skyline_)
				{
					int end = segment.x + segment.width;
					if (end <= x || segment.x >= x + width)
					{
						next.push_back(segment);
						continue;
					}
					if (segment.x < x)
						next.push_back({segment.x, segment.y, x - segment.x});
					if (segment.x <= x)
						next.push_back({x, top, width});
					if (end > x + width)
						next.push_back({x + width, segment.y, end - x - width});
				}
				// neighbours as high as each other are one
				skyline_.clear();
				for (const auto& segment : next)
				{
					if (!skyline_.empty() && skyline_.back().y == segment.y)
						skyline_.back().width += segment.width;
					else
						skyline_.push_back(segment);
				}
			}
		};

		/// A lightmap's light as a block of a page: its styles added up, each as the engine draws it while it's on, and a
		/// bumped one's four maps side by side
		Page BlockOf(const gmxmap::Lightmap& lightmap)
		{
			Page block;
			int maps = lightmap.MapCount();
			block.width = lightmap.width * maps;
			block.height = lightmap.height;
			block.texels.assign(static_cast<std::size_t>(block.width) * block.height, math::Vector3f{});
			std::size_t luxels = static_cast<std::size_t>(lightmap.width) * lightmap.height;
			for (int style = 0; style < lightmap.StyleCount(); ++style)
			{
				for (int map = 0; map < maps; ++map)
				{
					const auto* in = lightmap.luxels.data() + (static_cast<std::size_t>(style) * maps + map) * luxels;
					for (int y = 0; y < lightmap.height; ++y)
					{
						for (int x = 0; x < lightmap.width; ++x)
						{
							const auto& c = in[static_cast<std::size_t>(y) * lightmap.width + x];
							float scale = std::ldexp(1.0f / 255.0f, c.exponent);
							auto& out = block.texels[static_cast<std::size_t>(y) * block.width + static_cast<std::size_t>(map * lightmap.width + x)];
							out.x += c.r * scale;
							out.y += c.g * scale;
							out.z += c.b * scale;
						}
					}
				}
			}
			return block;
		}

		/// How far from the eye, in its own sizes, a node gives way to its children
		constexpr double GroundSplit = 2.5;
		/// World units a sea's texture's texel spans, Hammer's default scale
		constexpr double SeaTexelSize = 0.25;

		/// Whether a sea's surface is over a square of ground that's lowest at low
		bool SeaOver(const gmxmap::Sea& sea, double x0, double y0, double x1, double y1, double low)
		{
			return low < sea.surface && sea.areaMin[0] < x1 && sea.areaMax[0] > x0 && sea.areaMin[1] < y1 && sea.areaMax[1] > y0;
		}

		/// Ground meshes made a frame at most, and for how long, and kept at most
		constexpr int GroundMeshesPerFrame = 48;
		constexpr auto GroundMeshTime = std::chrono::milliseconds(4);
		constexpr int GroundMeshesKept = 3072;
		/// Nodes this many levels below the roots have their meshes from the start, and keep them
		constexpr int GroundLevelsKept = 4;
		/// 16 bit indices
		constexpr std::size_t MeshVertexLimit = 65536;
		/// How long a frame makes Drawn meshes for (one at least), and their vertices kept at most
		constexpr auto DrawnMeshTime = std::chrono::milliseconds(3);
		constexpr std::size_t DrawnVerticesKept = 12'000'000;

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

		/// World units between the ground's luxels
		double GroundLuxelSize(const level::Level& level)
		{
			return level.world.groundLuxelSize > 0.0f ? level.world.groundLuxelSize : gmxmap::DefaultGroundLuxelSize;
		}

		/// A column's baked light at a point in the world, between its luxels, in one of its maps
		math::Vector3f ColumnLightAt(const level::Level& level, const std::vector<Page>& columnLight, double x, double y, int map)
		{
			const auto* column = level.ColumnAt(level.TileIndexOf(x), level.TileIndexOf(y));
			if (!column)
				column = level.ColumnAt(level.TileIndexOf(x - 1.0), level.TileIndexOf(y - 1.0));
			if (!column)
				return {};
			const auto& lightmap = level.light.lightmaps.columns[static_cast<std::size_t>(column - level.columns.data())];
			const auto& block = columnLight[static_cast<std::size_t>(column - level.columns.data())];
			if (block.texels.empty())
				return {};
			int width = lightmap.width;
			double spacing = GroundLuxelSize(level);
			double u = std::clamp((x - column->record.index[0] * level.TileSize()) / spacing, 0.0, width - 1.0);
			double v = std::clamp((y - column->record.index[1] * level.TileSize()) / spacing, 0.0, lightmap.height - 1.0);
			int i = std::max(std::min(static_cast<int>(u), width - 2), 0), j = std::max(std::min(static_cast<int>(v), lightmap.height - 2), 0);
			double fu = std::clamp(u - i, 0.0, 1.0), fv = std::clamp(v - j, 0.0, 1.0);
			map = std::min(map, lightmap.MapCount() - 1);
			auto at = [&](int a, int b) {
				return math::Vector3d(block.texels[static_cast<std::size_t>(std::min(b, lightmap.height - 1)) * block.width +
					static_cast<std::size_t>(map * width + std::min(a, width - 1))]);
			};
			auto bottom = at(i, j) * (1.0 - fu) + at(i + 1, j) * fu;
			auto top = at(i, j + 1) * (1.0 - fu) + at(i + 1, j + 1) * fu;
			return (bottom * (1.0 - fv) + top * fv).ToFloat();
		}

		/// The columns as the quadtree's leaves, and the nodes above them up to one root. With baked light, each node gets a
		/// light block on a page: a column its own lightmap, a coarser node a luxel per vertex taken from the columns' light
		void BuildGround(const level::Level& level, Pages& packed, Ground& ground)
		{
			const auto& world = level.world;
			if (level.columns.empty())
				return;
			bool baked = level.light.Baked();
			std::vector<Page> columnLight(level.columns.size());
			if (baked)
			{
				std::vector<std::size_t> order(level.columns.size());
				std::iota(order.begin(), order.end(), std::size_t{0});
				std::for_each(std::execution::par, order.begin(), order.end(), [&](std::size_t c) {
					if (!level.light.lightmaps.columns[c].luxels.empty())
						columnLight[c] = BlockOf(level.light.lightmaps.columns[c]);
				});
			}
			std::unordered_map<std::uint64_t, std::int32_t> index;
			for (std::size_t c = 0; c < level.columns.size(); ++c)
			{
				const auto& column = level.columns[c];
				GroundNode node;
				if (!columnLight[c].texels.empty())
				{
					auto place = packed.Add(columnLight[c], level.light.lightmaps.columns[c].MapCount());
					node.lightPage = static_cast<int>(place.page);
					node.lightX = place.x;
					node.lightY = place.y;
					node.lightSpacing = GroundLuxelSize(level);
					node.mapWidth = level.light.lightmaps.columns[c].bumped ? place.mapWidth : 0;
				}
				node.x = column.record.index[0];
				node.y = column.record.index[1];
				node.material = column.record.material;
				node.bounds = {{node.x * world.tileSize, node.y * world.tileSize, column.record.heightMin * world.heightScale + world.heightOffset},
					{(node.x + 1) * world.tileSize, (node.y + 1) * world.tileSize, column.record.heightMax * world.heightScale + world.heightOffset}};
				// up to the surfaces of the seas over it, which show where the seabed is out of view
				for (const auto& sea : level.seas)
				{
					if (SeaOver(sea, node.bounds.min.x, node.bounds.min.y, node.bounds.max.x, node.bounds.max.y, node.bounds.min.z))
						node.bounds.max.z = std::max(node.bounds.max.z, sea.surface);
				}
				index.emplace(NodeKey(0, node.x, node.y), static_cast<std::int32_t>(ground.nodes.size()));
				ground.nodes.push_back(node);
			}
			std::size_t levelStart = 0;
			// the level below's light blocks, from levelStart: the columns' lightmaps under the first
			std::vector<Page> below;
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
				// a coarser node's light without its bump maps: a bumped material reads the one map for each of them, as
				// the map width is 0, which lights it as flat.
				// Each vertex the level below's light around it, weighted 1 2 1 each way, as a mip is made: point samples of
				// the ground under a road, in its shadow, would spread it over the coarse cells
				if (baked)
				{
					auto cells = static_cast<int>(world.samplesPerColumn - 1);
					int lower = levelIndex - 1;
					double lowerSize = world.tileSize * static_cast<double>(1ll << lower);
					double lowerCell = lowerSize / cells;
					auto lightBelow = [&](double x, double y, math::Vector3d& out) {
						if (lower == 0)
						{
							if (!level.ColumnAt(level.TileIndexOf(x), level.TileIndexOf(y)) &&
								!level.ColumnAt(level.TileIndexOf(x - 1.0), level.TileIndexOf(y - 1.0)))
								return false;
							out = math::Vector3d(ColumnLightAt(level, columnLight, x, y, 0));
							return true;
						}
						auto baseX = static_cast<std::int64_t>(std::floor(x / lowerSize)), baseY = static_cast<std::int64_t>(std::floor(y / lowerSize));
						// a point on a node's edge is in either
						for (int k = 0; k < 4; ++k)
						{
							auto nx = baseX - (k & 1), ny = baseY - (k >> 1);
							double u = (x - static_cast<double>(nx) * lowerSize) / lowerCell, v = (y - static_cast<double>(ny) * lowerSize) / lowerCell;
							if (u < 0.0 || v < 0.0 || u > cells || v > cells)
								continue;
							auto found = index.find(NodeKey(lower, static_cast<std::int32_t>(nx), static_cast<std::int32_t>(ny)));
							if (found == index.end() || static_cast<std::size_t>(found->second) < levelStart)
								continue;
							const auto& block = below[static_cast<std::size_t>(found->second) - levelStart];
							if (block.texels.empty())
								continue;
							int i = std::min(static_cast<int>(u), cells - 1), j = std::min(static_cast<int>(v), cells - 1);
							double fu = u - i, fv = v - j;
							auto at = [&](int a, int b) { return math::Vector3d(block.texels[static_cast<std::size_t>(b) * block.width + static_cast<std::size_t>(a)]); };
							out = (at(i, j) * (1.0 - fu) + at(i + 1, j) * fu) * (1.0 - fv) + (at(i, j + 1) * (1.0 - fu) + at(i + 1, j + 1) * fu) * fv;
							return true;
						}
						return false;
					};
					std::vector<Page> blocks(ground.nodes.size() - levelEnd);
					std::vector<std::size_t> order(blocks.size());
					std::iota(order.begin(), order.end(), std::size_t{0});
					std::for_each(std::execution::par, order.begin(), order.end(), [&](std::size_t k) {
						const auto& node = ground.nodes[levelEnd + k];
						double size = world.tileSize * static_cast<double>(1ll << node.level);
						double cell = size / cells;
						Page block{cells + 1, cells + 1, {}};
						block.texels.resize(static_cast<std::size_t>(block.width) * block.height);
						constexpr double Weights[3] = {1.0, 2.0, 1.0};
						for (int j = 0; j <= cells; ++j)
						{
							for (int i = 0; i <= cells; ++i)
							{
								math::Vector3d sum{}, value{};
								double weight = 0.0;
								for (int dy = -1; dy <= 1; ++dy)
								{
									for (int dx = -1; dx <= 1; ++dx)
									{
										if (!lightBelow(node.x * size + i * cell + dx * lowerCell, node.y * size + j * cell + dy * lowerCell, value))
											continue;
										double w = Weights[dx + 1] * Weights[dy + 1];
										sum += value * w;
										weight += w;
									}
								}
								if (weight > 0.0)
									block.texels[static_cast<std::size_t>(j) * block.width + static_cast<std::size_t>(i)] = (sum / weight).ToFloat();
							}
						}
						blocks[k] = std::move(block);
					});
					for (std::size_t k = 0; k < blocks.size(); ++k)
					{
						auto& node = ground.nodes[levelEnd + k];
						auto place = packed.Add(blocks[k]);
						node.lightPage = static_cast<int>(place.page);
						node.lightX = place.x;
						node.lightY = place.y;
						node.lightSpacing = world.tileSize * static_cast<double>(1ll << node.level) / cells;
						node.mapWidth = 0;
					}
					below = std::move(blocks);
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
			double textureWidth = std::max(1, Virtual<int (*)(void*)>(material, layout.mappingWidthSlot)(material));
			double textureHeight = std::max(1, Virtual<int (*)(void*)>(material, layout.mappingHeightSlot)(material));
			double originU = std::floor(corner.x / texelSize / textureWidth) * textureWidth;
			double originV = std::floor(-corner.y / texelSize / textureHeight) * textureHeight;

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
					if (node.lightPage != NoPage)
					{
						auto [pageWidth, pageHeight] = graphics.pageSizes[static_cast<std::size_t>(node.lightPage)];
						out.lightmap[0] = static_cast<float>((node.lightX + p.x / node.lightSpacing + 0.5) / pageWidth);
						out.lightmap[1] = static_cast<float>((node.lightY + p.y / node.lightSpacing + 0.5) / pageHeight);
						out.lightmapOffset = static_cast<float>(node.mapWidth) / static_cast<float>(pageWidth);
					}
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
			platform::DeviceMemoryTag tag("ground meshes");
			node.mesh = MakeMesh(context, material, vertices, indices);
			if (node.mesh)
			{
				Virtual<void (*)(void*)>(material, layout.materialAddRefSlot)(material);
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
					double textureWidth = std::max(1, Virtual<int (*)(void*)>(material, layout.mappingWidthSlot)(material));
					double textureHeight = std::max(1, Virtual<int (*)(void*)>(material, layout.mappingHeightSlot)(material));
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
					platform::DeviceMemoryTag tag("sea meshes");
					auto* mesh = MakeMesh(context, material, vertices, indices);
					if (!mesh)
						continue;
					Virtual<void (*)(void*)>(material, layout.materialAddRefSlot)(material);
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
					Virtual<void (*)(void*, void*, void*)>(c, layout.bindSlot)(c, water.material, nullptr);
					Virtual<void (*)(void*)>(c, layout.pushMatrixSlot)(c);
					Virtual<void (*)(void*, float, float, float)>(c, layout.translateSlot)(c, static_cast<float>(offset.x), static_cast<float>(offset.y),
						static_cast<float>(offset.z));
					Virtual<void (*)(void*, int, int)>(water.mesh, DrawSlot)(water.mesh, -1, 0);
					Virtual<void (*)(void*)>(c, layout.popMatrixSlot)(c);
				}
			}
		}

		/// -gmx_lod_scale: how many times further than built for the LOD's nodes switch to their children. 1 by default
		double LodScale()
		{
			static const double scale = [] {
				auto value = platform::LaunchOptionValue("-gmx_lod_scale");
				double parsed = value ? std::atof(value->c_str()) : 0.0;
				return parsed > 0.0 ? parsed : 1.0;
			}();
			return scale;
		}

		/// Water's reflections and refractions switch to coarser nodes at this share of the distance
		constexpr double WaterLodScale = 0.25;
		/// The same for the depth past the split, which only hides the engine's entities out there
		constexpr double DepthLodScale = 0.25;
		/// Within this times its switch distance, what a node gives way to is asked for
		constexpr double LodAhead = 1.5;

		double BoxDistance(const math::Vector3d& point, const partition::Bounds& box)
		{
			double sum = 0.0;
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				double outside = std::max({box.min[axis] - point[axis], 0.0, point[axis] - box.max[axis]});
				sum += outside * outside;
			}
			return std::sqrt(sum);
		}

		/// The world's opaque meshes by the LOD tree, from its root: a node as its own meshes once the eye is further than its
		/// switch distance times scale from it, else its children, and a level 1 node's tiles near the eye once they're made
		void DrawLod(const level::Level& level, const Graphics& graphics, const math::Vector3d& eye, double scale,
			const std::function<bool(const partition::Bounds&)>& visible, const std::function<void(const Drawn&)>& draw)
		{
			auto ready = [&](const std::vector<std::uint32_t>& list) {
				bool all = true;
				for (auto i : list)
					all = DrawnReady(graphics, graphics.drawn[i]) && all;
				return all;
			};
			std::vector<std::uint32_t> stack{0};
			while (!stack.empty())
			{
				auto n = stack.back();
				stack.pop_back();
				const auto& lod = graphics.lod[n];
				const auto& node = level.lodNodes[n];
				if (lod.bounds.min.x > lod.bounds.max.x || !visible(lod.bounds))
					continue;
				double distance = BoxDistance(eye, lod.bounds);
				if (!lod.own.empty() && distance > node.switchDistance * scale)
				{
					// what's drawn nearer, asked for ahead
					if (distance < node.switchDistance * scale * LodAhead)
					{
						if (node.level <= 1)
							ready(lod.detail);
						for (std::uint32_t c = 0; node.level > 1 && c < node.childCount; ++c)
							ready(graphics.lod[node.firstChild + c].own);
					}
					for (auto i : lod.own)
						draw(graphics.drawn[i]);
					continue;
				}
				if (node.level <= 1)
				{
					// its own meshes until its tiles' are all made
					bool tiles = ready(lod.detail) || lod.own.empty();
					for (auto i : tiles ? lod.detail : lod.own)
						draw(graphics.drawn[i]);
					continue;
				}
				for (std::uint32_t c = 0; c < node.childCount; ++c)
					stack.push_back(node.firstChild + c);
			}
		}

		/// Tiles a side of the squares whose meshes are drawn together, a static mesh for each material and lightmap page
		constexpr std::int64_t MergeTiles = 16;

		struct MergeKey
		{
			std::int64_t x = 0;
			std::int64_t y = 0;
			std::int64_t z = 0;
			void* material = nullptr;
			int page = NoPage;
			std::uint32_t node = NoNode;
			bool lod = false;

			auto operator<=>(const MergeKey&) const = default;
		};

		/// A mesh, from corner, into the batch of its key (but its material and page) from keyCorner. A batch that would pass
		/// 16 bit indices is added first
		void Merge(State& state, const level::Level& level, Graphics& graphics, std::map<MergeKey, Planned>& batches, MergeKey key,
			const math::Vector3d& keyCorner, const math::Vector3d& corner, DrawnPiece piece, int page)
		{
			const auto& mesh = MeshOf(level, piece);
			auto* material = WorldMaterial(state, level.MaterialName(mesh.material));
			if (!material || mesh.vertexCount == 0 || mesh.indexCount == 0 || mesh.vertexCount > MeshVertexLimit)
				return;
			// the mapping size precaches the material, which its vertex format needs
			Virtual<int (*)(void*)>(material, layout.mappingWidthSlot)(material);
			key.material = material;
			key.page = page;
			auto [found, added] = batches.try_emplace(key);
			auto& batch = found->second;
			if (added)
				batch.corner = keyCorner;
			if (batch.vertices + mesh.vertexCount > MeshVertexLimit)
				Add(graphics, material, batch, page, key.node, key.lod);
			piece.offset = (corner - batch.corner).ToFloat();
			for (std::uint32_t v = 0; v < mesh.vertexCount; ++v)
			{
				const auto& position = level.vertices[mesh.vertexFirst + v].position;
				math::Vector3f at{position[0] + piece.offset.x, position[1] + piece.offset.y, position[2] + piece.offset.z};
				Grow(batch.bounds, batch.corner + math::Vector3d(at));
			}
			batch.vertices += mesh.vertexCount;
			batch.indices += mesh.indexCount;
			batch.pieces.push_back(piece);
		}

		void Build(State& state, const level::Level& level)
		{
			auto started = std::chrono::steady_clock::now();
			state.resets = platform::DeviceResets();
			RenderContext context(state.materials);
			if (!context)
				return;
			auto graphics = std::make_unique<Graphics>();
			const auto& light = level.light;
			int hdrType = HdrType(state);
			// each page made as soon as it's filled, so only the one being filled is held as floats
			Pages packed;
			if (hdrType == 0 && DxtPages())
				packed.align = 4;
			bool pagesMade = true;
			packed.filled = [&](Page& page) {
				int format = Rgba8888;
				auto bits = PageBits(page, hdrType, format);
				page.texels = std::vector<math::Vector3f>();
				if (format == Bgra8888 && DxtPages() && page.width % 4 == 0 && page.height % 4 == 0)
				{
					bits = Dxt1Of(bits, page.width, page.height);
					format = Dxt1;
				}
				auto* texture = pagesMade ? MakePage(state, page, bits, format, hdrType) : nullptr;
				if (!texture)
				{
					pagesMade = false;
					return;
				}
				graphics->pages.push_back(texture);
				graphics->pageSizes.emplace_back(page.width, page.height);
				graphics->light.pageSizes.emplace_back(page.width, page.height);
			};

			std::vector<Page> meshLight(light.Baked() ? level.meshes.size() + level.lodMeshes.size() : 0);
			// held here while the pages are made, each let go of as it's converted
			auto meshLightmaps = light.Baked() ? light.TakeMeshLightmaps() : std::vector<gmxmap::Lightmap>{};
			if (meshLightmaps.size() != level.meshes.size() + level.lodMeshes.size())
				meshLight.clear();
			std::map<MergeKey, Planned> batches;
			// with a LOD tree, tiles' meshes are batched by their level 1 node, which a node further up can be drawn instead of
			bool tree = level.lodNodes.size() > 1;
			std::vector<std::uint32_t> parent(level.lodNodes.size(), NoNode);
			for (std::uint32_t n = 0; n < level.lodNodes.size(); ++n)
			{
				for (std::uint32_t c = 0; c < level.lodNodes[n].childCount; ++c)
					parent[level.lodNodes[n].firstChild + c] = n;
			}
			auto nodeCorner = [&](std::uint32_t n) {
				const auto& node = level.lodNodes[n];
				double width = std::ldexp(level.TileSize(), static_cast<int>(node.level));
				return math::Vector3d{node.index[0] * width, node.index[1] * width, node.index[2] * width};
			};
			auto tileKey = [&](const gmxmap::Tile& tile, math::Vector3d& corner) {
				if (tree && tile.lodNode < parent.size() && parent[tile.lodNode] != NoNode)
				{
					auto node = parent[tile.lodNode];
					corner = nodeCorner(node);
					return MergeKey{.node = node};
				}
				MergeKey key{FloorDivide(tile.index[0], MergeTiles), FloorDivide(tile.index[1], MergeTiles), FloorDivide(tile.index[2], MergeTiles)};
				corner = math::Vector3d{static_cast<double>(key.x), static_cast<double>(key.y), static_cast<double>(key.z)} *
					(static_cast<double>(MergeTiles) * level.TileSize());
				return key;
			};
			// a mesh's piece, its light where place put it
			auto pieceOf = [&](std::uint32_t mesh, bool lod, const std::optional<Pages::Place>& place, int mapWidth) {
				DrawnPiece piece{mesh, lod, place.has_value()};
				if (place)
				{
					piece.lightX = place->x;
					piece.lightY = place->y;
					piece.mapWidth = mapWidth;
				}
				return piece;
			};
			graphics->light.meshes.assign(level.meshes.size(), {});
			// a square's tiles together, so its meshes' light shares pages
			std::vector<const gmxmap::Tile*> tiles;
			for (const auto& tile : level.tiles)
				tiles.push_back(&tile);
			auto square = [](const gmxmap::Tile* tile) {
				return std::tuple(FloorDivide(tile->index[2], MergeTiles), FloorDivide(tile->index[1], MergeTiles), FloorDivide(tile->index[0], MergeTiles));
			};
			std::ranges::stable_sort(tiles, {}, square);
			// the meshes' light a batch at a time, ahead of the meshes being placed
			std::vector<std::uint32_t> lightOrder;
			for (const auto* tile : tiles)
			{
				for (std::uint32_t m = 0; m < tile->meshCount; ++m)
					lightOrder.push_back(tile->meshFirst + m);
			}
			// then the LOD nodes' meshes, after the tiles' in LIGHTMAPS
			for (std::uint32_t n = 0; tree && n < level.lodNodes.size(); ++n)
			{
				for (std::uint32_t m = level.lodNodes[n].meshFirst; m < level.lodNodes[n].meshFirst + level.lodNodes[n].meshCount; ++m)
					lightOrder.push_back(static_cast<std::uint32_t>(level.meshes.size() + m));
			}
			std::size_t lightNext = 0;
			constexpr std::size_t LightBatch = 256;
			auto lightAhead = [&] {
				auto end = std::min(lightNext + LightBatch, meshLight.empty() ? std::size_t{0} : lightOrder.size());
				std::for_each(std::execution::par, lightOrder.begin() + lightNext, lightOrder.begin() + end, [&](std::uint32_t m) {
					if (!meshLightmaps[m].luxels.empty())
					{
						meshLight[m] = BlockOf(meshLightmaps[m]);
						std::vector<gmxmap::ColorRGBExp32>().swap(meshLightmaps[m].luxels);
					}
				});
				lightNext = end;
			};
			std::size_t placed = 0;
			for (const auto* tilePointer : tiles)
			{
				const auto& tile = *tilePointer;
				for (std::uint32_t m = 0; m < tile.meshCount; ++m)
				{
					auto meshIndex = tile.meshFirst + m;
					if (placed++ == lightNext)
						lightAhead();
					// its chart's lightmap, placed on a page
					std::optional<Pages::Place> place;
					int mapWidth = 0;
					if (!meshLight.empty() && !meshLight[meshIndex].texels.empty())
					{
						const auto& lightmap = meshLightmaps[meshIndex];
						place = packed.Add(meshLight[meshIndex], lightmap.MapCount());
						meshLight[meshIndex] = {};
						mapWidth = lightmap.bumped ? place->mapWidth : 0;
						graphics->light.meshes[meshIndex] = {static_cast<int>(place->page), static_cast<double>(place->x),
							static_cast<double>(place->y), mapWidth};
					}
					math::Vector3d keyCorner;
					auto key = tileKey(tile, keyCorner);
					auto corner = level.Corner(tile);
					Merge(state, level, *graphics, batches, key, keyCorner, corner, pieceOf(meshIndex, false, place, mapWidth),
						place ? static_cast<int>(place->page) : NoPage);
					const auto& local = level.meshBounds[meshIndex];
					graphics->meshBounds.push_back({local.min + corner, local.max + corner});
				}
			}
			// the LOD nodes' own meshes, each node's batched together
			for (std::uint32_t n = 0; tree && n < level.lodNodes.size(); ++n)
			{
				const auto& node = level.lodNodes[n];
				auto corner = nodeCorner(n);
				for (std::uint32_t m = node.meshFirst; m < node.meshFirst + node.meshCount; ++m)
				{
					std::optional<Pages::Place> place;
					int mapWidth = 0;
					auto lightIndex = level.meshes.size() + m;
					if (placed++ == lightNext)
						lightAhead();
					if (!meshLight.empty() && !meshLight[lightIndex].texels.empty())
					{
						const auto& lightmap = meshLightmaps[lightIndex];
						place = packed.Add(meshLight[lightIndex], lightmap.MapCount());
						meshLight[lightIndex] = {};
						mapWidth = lightmap.bumped ? place->mapWidth : 0;
					}
					Merge(state, level, *graphics, batches, MergeKey{.node = n, .lod = true}, corner, corner, pieceOf(m, true, place, mapWidth),
						place ? static_cast<int>(place->page) : NoPage);
				}
			}
			for (auto& [key, batch] : batches)
				Add(*graphics, key.material, batch, key.page, key.node, key.lod);
			batches.clear();
			// fewer material and page changes between draws
			std::ranges::stable_sort(graphics->drawn, {}, [](const Drawn& drawn) { return std::tuple(drawn.material, drawn.page); });
			if (tree)
			{
				graphics->lod.assign(level.lodNodes.size(), LodDraw{{}, {}, Empty});
				for (std::uint32_t i = 0; i < graphics->drawn.size(); ++i)
				{
					const auto& drawn = graphics->drawn[i];
					if (drawn.node == NoNode || drawn.translucent)
						continue;
					auto& draw = graphics->lod[drawn.node];
					(drawn.lod ? draw.own : draw.detail).push_back(i);
					Grow(draw.bounds, drawn.bounds.min);
					Grow(draw.bounds, drawn.bounds.max);
				}
				// children come after their parents
				for (auto n = level.lodNodes.size(); n-- > 1;)
				{
					if (parent[n] != NoNode && graphics->lod[n].bounds.min.x <= graphics->lod[n].bounds.max.x)
					{
						Grow(graphics->lod[parent[n]].bounds, graphics->lod[n].bounds.min);
						Grow(graphics->lod[parent[n]].bounds, graphics->lod[n].bounds.max);
					}
				}
			}

			// the ground's quadtree over the columns
			if (!level.columns.empty() && GroundVertices(level.world.samplesPerColumn) > MeshVertexLimit)
				Log::Error("map {}: its ground columns have {} samples a side, more than a mesh holds, so the ground isn't drawn", level.name,
					level.world.samplesPerColumn);
			BuildGround(level, packed, graphics->ground);
			// the columns are the ground's first nodes
			graphics->light.groundSpacing = GroundLuxelSize(level);
			for (std::size_t c = 0; c < level.columns.size() && c < graphics->ground.nodes.size(); ++c)
			{
				const auto& node = graphics->ground.nodes[c];
				graphics->light.columns.push_back({node.lightPage, node.lightX, node.lightY, node.mapWidth});
			}

			packed.Finish();
			if (!pagesMade)
			{
				Log::Error("map {}: a lightmap page wasn't made, its world isn't drawn", level.name);
				state.graphics = std::move(graphics);
				Release(state);
				return;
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

			// the instances, a set of static props per tile at its corner, lit by the baked ambient light, or fullbright as the
			// engine draws models on an unlit map
			// each model loaded first, then the tiles' props made on all threads
			std::vector<bool> used(level.models.size());
			for (const auto& instance : level.instances)
			{
				if (instance.model < used.size())
					used[instance.model] = true;
			}
			for (std::size_t m = 0; m < level.models.size(); ++m)
			{
				if (used[m] && level.models[m].kind == gmxmap::StudioModel)
					LoadPropModel(level.String(level.models[m].name));
			}
			std::vector<const gmxmap::Tile*> propTiles;
			for (const auto& tile : level.tiles)
			{
				if (tile.instanceCount)
					propTiles.push_back(&tile);
			}
			std::vector<std::shared_ptr<const StaticProps>> tileProps(propTiles.size());
			std::vector<std::size_t> propOrder(propTiles.size());
			std::iota(propOrder.begin(), propOrder.end(), std::size_t{0});
			std::for_each(std::execution::par, propOrder.begin(), propOrder.end(), [&](std::size_t t) {
				const auto& tile = *propTiles[t];
				auto corner = level.Corner(tile);
				std::vector<world::Prop> props;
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
					auto index = static_cast<std::size_t>(tile.instanceFirst + i);
					if (index < light.instances.size())
					{
						for (const auto& c : light.instances[index])
						{
							float scale = std::ldexp(1.0f / 255.0f, c.exponent);
							prop.vertexLight.push_back({c.r * scale, c.g * scale, c.b * scale});
						}
					}
					props.push_back(std::move(prop));
				}
				auto ambientAt = [&](const math::Vector3d& point) {
					world::LightCube cube;
					cube.faces.fill({1.0f, 1.0f, 1.0f});
					if (auto baked = light.Baked() ? level.AmbientAt(point + corner) : std::nullopt)
						std::copy(baked->begin(), baked->end(), cube.faces.begin());
					return cube;
				};
				tileProps[t] = StaticPropsOf(props, ambientAt);
			});
			for (std::size_t t = 0; t < propTiles.size(); ++t)
			{
				if (tileProps[t])
				{
					graphics->props.push_back({tileProps[t], level.Corner(*propTiles[t]), 0});
					graphics->propBounds.push_back(level.BoundsOf(*propTiles[t]));
				}
			}

			graphics->field = PropFieldOf(graphics->props, level.TileSize());
			Log::Info("map {}: {} meshes, {} ground nodes ({} drawn from the start), {} lightmap pages and {} prop sets made in {:.0f} ms",
				level.name, graphics->drawn.size(), ground.nodes.size(), ground.meshes, graphics->pages.size(), graphics->props.size(),
				std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
			platform::LogDeviceMemory();
			graphics->worker = std::make_unique<DrawnWorker>(state.level, *graphics);
			state.graphics = std::move(graphics);
		}

		/// Where the engine sets mat_fullbright 1 for a map without lighting data: after printing "Level unlit", lea rcx,
		/// mat_fullbright then call ConVar::SetValue(int) (engine.dll 0x1800f05b2 in 2026.12.03). A GMX map's stub is such a
		/// map, though its world can have light
		void FindFullbright(State& state)
		{
			auto engine = platform::FindLoadedModule("engine.dll");
			if (!engine)
				return;
			auto message = sites::LevelUnlitMessage.Get();
			auto reach = sites::FullbrightReach.Get();
			if (!message || !reach)
			{
				Log::Warning("level renderer: {}, mat_fullbright stays as the engine sets it", !message ? message.error() : reach.error());
				return;
			}
			auto image = engine->image;
			auto text = std::search(image.begin(), image.end(), reinterpret_cast<const std::byte*>(message->data()),
				reinterpret_cast<const std::byte*>(message->data() + message->size()));
			if (text == image.end())
			{
				Log::Warning("level renderer: engine.dll has no \"Level unlit\" message, mat_fullbright stays as the engine sets it");
				return;
			}
			auto messageAt = engine->base + static_cast<std::uintptr_t>(text - image.begin());
			auto code = reinterpret_cast<std::uintptr_t>(engine->code.data());
			for (std::size_t i = 0; i + 7 <= engine->code.size(); ++i)
			{
				auto at = code + i;
				// lea rcx, [rip + message]
				if (ReadAt<std::uint8_t>(at) != 0x48 || ReadAt<std::uint8_t>(at + 1) != 0x8D || ReadAt<std::uint8_t>(at + 2) != 0x0D ||
					RelativeTarget(at + 3) != messageAt)
					continue;
				for (std::uintptr_t next = at + 7; next < at + static_cast<std::uintptr_t>(*reach); ++next)
				{
					auto lea = sites::FullbrightConVar.ResolveAt(next);
					if (!lea)
						continue;
					auto convar = lea->Capture<std::uintptr_t>("convar");
					auto call = CallTarget(next + 7);
					if (!convar || !call)
						break;
					state.fullbright = reinterpret_cast<void*>(*convar);
					state.setFullbright = reinterpret_cast<SetIntValueFn>(*call);
					return;
				}
				break;
			}
			Log::Warning("level renderer: mat_fullbright not found after the \"Level unlit\" message, it stays as the engine sets it");
		}

		/// The light a map load reads: the one the material system draws with
		level::LightRange LightRangeNow()
		{
			auto& state = Current();
			if (!state.hardware)
				state.hardware = Interface("materialsystem.dll", HardwareConfigVersion);
			if (!state.hardware)
				return level::LightRange::None;
			return HdrType(state) != 0 ? level::LightRange::Hdr : level::LightRange::Ldr;
		}

		/// Binds a draw's lightmap: its page, or the engine's white one
		void BindLight(const State& state, void* c, void* material, int page)
		{
			if (page != NoPage)
				Virtual<void (*)(void*, void*)>(c, layout.bindLightmapTextureSlot)(c, state.graphics->pages[static_cast<std::size_t>(page)]);
			else
				Virtual<void (*)(void*, int)>(c, layout.bindLightmapPageSlot)(c, WhitePageOf(material));
		}

		/// The least and most a plane gives over a box, a view's depth for DepthSplitView::depth
		std::pair<double, double> DepthRange(const std::array<double, 4>& plane, const math::Vector3d& mins, const math::Vector3d& maxs)
		{
			double middle = plane[3], spread = 0.0;
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				middle += plane[axis] * (mins[axis] + maxs[axis]) * 0.5;
				spread += std::abs(plane[axis]) * (maxs[axis] - mins[axis]) * 0.5;
			}
			return {middle - spread, middle + spread};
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
				Virtual<void (*)(void*, void*, void*)>(c, layout.bindSlot)(c, node.drawnMaterial, nullptr);
				BindLight(state, c, node.drawnMaterial, node.lightPage);
				auto offset = math::Vector3d{node.x * size, node.y * size, 0.0} - frame;
				Virtual<void (*)(void*)>(c, layout.pushMatrixSlot)(c);
				Virtual<void (*)(void*, float, float, float)>(c, layout.translateSlot)(c, static_cast<float>(offset.x), static_cast<float>(offset.y),
					static_cast<float>(offset.z));
				Virtual<void (*)(void*, int, int)>(node.mesh, DrawSlot)(node.mesh, -1, 0);
				Virtual<void (*)(void*)>(c, layout.popMatrixSlot)(c);
			}
		}

		/// How far past the view's edges SeaNearView looks, as the sine of the angle
		const double SeaSightMargin = std::sin(15.0 * std::numbers::pi / 180.0);

		/// The surfaces of the seas over the ground nodes DrawGround would draw that are in the view, widened by
		/// SeaSightMargin, as squares. Past SeaAreasKept they're merged into squares of a grid over them all
		std::vector<SeaArea> SeaNearView(const State& state, const std::array<engine::FrustumPlane, 6>& frustum, const math::Vector3d& frame,
			const math::Vector3d& eye)
		{
			const auto& ground = state.graphics->ground;
			const auto& level = *state.level;
			auto inView = [&](const math::Vector3d& low, const math::Vector3d& high) {
				math::Vector3d farthest{std::max(std::abs(low.x - eye.x), std::abs(high.x - eye.x)), std::max(std::abs(low.y - eye.y), std::abs(high.y - eye.y)),
					std::max(std::abs(low.z - eye.z), std::abs(high.z - eye.z))};
				double slack = SeaSightMargin * math::Length(farthest);
				for (const auto& plane : frustum)
				{
					math::Vector3d corner{plane.normal.x >= 0.0f ? high.x : low.x, plane.normal.y >= 0.0f ? high.y : low.y, plane.normal.z >= 0.0f ? high.z : low.z};
					if (math::Dot(math::Vector3d(plane.normal), corner - frame) < plane.distance - slack)
						return false;
				}
				return true;
			};
			std::vector<SeaArea> areas;
			std::vector<std::int32_t> stack(ground.roots.begin(), ground.roots.end());
			while (!stack.empty())
			{
				const auto& node = ground.nodes[static_cast<std::size_t>(stack.back())];
				stack.pop_back();
				double size = level.world.tileSize * static_cast<double>(1ll << node.level);
				math::Vector3d corner{node.x * size, node.y * size, 0.0};
				math::Vector3d nearest{std::clamp(eye.x, node.bounds.min.x, node.bounds.max.x), std::clamp(eye.y, node.bounds.min.y, node.bounds.max.y),
					std::clamp(eye.z, node.bounds.min.z, node.bounds.max.z)};
				bool split = node.level > 0 && math::Length(nearest - eye) < GroundSplit * size;
				bool seen = false;
				for (const auto& sea : level.seas)
				{
					if (!SeaOver(sea, corner.x, corner.y, corner.x + size, corner.y + size, node.bounds.min.z))
						continue;
					SeaArea area{std::max(corner.x, sea.areaMin[0]), std::max(corner.y, sea.areaMin[1]), std::min(corner.x + size, sea.areaMax[0]),
						std::min(corner.y + size, sea.areaMax[1]), sea.surface};
					if (!inView({area.x0, area.y0, area.surface}, {area.x1, area.y1, area.surface}))
						continue;
					seen = true;
					if (!split)
						areas.push_back(area);
				}
				if (!seen || !split)
					continue;
				for (auto child : node.children)
				{
					if (child >= 0)
						stack.push_back(child);
				}
			}
			if (areas.size() <= SeaAreasKept)
				return areas;
			// a grid of SeaAreasKept squares over them, by surface height
			std::map<double, std::vector<SeaArea>> bySurface;
			for (const auto& area : areas)
				bySurface[area.surface].push_back(area);
			std::vector<SeaArea> merged;
			const int cells = static_cast<int>(std::sqrt(static_cast<double>(SeaAreasKept) / static_cast<double>(bySurface.size())));
			for (const auto& [surface, list] : bySurface)
			{
				SeaArea all{1e300, 1e300, -1e300, -1e300, surface};
				for (const auto& area : list)
					all = {std::min(all.x0, area.x0), std::min(all.y0, area.y0), std::max(all.x1, area.x1), std::max(all.y1, area.y1), surface};
				if (cells < 2)
				{
					merged.push_back(all);
					continue;
				}
				double w = (all.x1 - all.x0) / cells, h = (all.y1 - all.y0) / cells;
				std::vector<SeaArea> grid(static_cast<std::size_t>(cells * cells), SeaArea{1e300, 1e300, -1e300, -1e300, surface});
				for (const auto& area : list)
				{
					int cx0 = std::clamp(static_cast<int>((area.x0 - all.x0) / w), 0, cells - 1), cx1 = std::clamp(static_cast<int>((area.x1 - all.x0) / w), 0, cells - 1);
					int cy0 = std::clamp(static_cast<int>((area.y0 - all.y0) / h), 0, cells - 1), cy1 = std::clamp(static_cast<int>((area.y1 - all.y0) / h), 0, cells - 1);
					for (int cy = cy0; cy <= cy1; ++cy)
						for (int cx = cx0; cx <= cx1; ++cx)
						{
							auto& cell = grid[static_cast<std::size_t>(cy * cells + cx)];
							cell = {std::min(cell.x0, area.x0), std::min(cell.y0, area.y0), std::max(cell.x1, area.x1), std::max(cell.y1, area.y1), surface};
						}
				}
				for (const auto& cell : grid)
				{
					if (cell.x0 <= cell.x1)
						merged.push_back(cell);
				}
			}
			return merged;
		}

		/// Whether a box in the world can be seen from an eye through the sea areas: its reflection when the eye is under
		/// their surface (a reflection's eye is the view's mirrored), what's under them when it's over
		bool SeenThroughSeas(const std::vector<SeaArea>& areas, const math::Vector3d& eye, const partition::Bounds& bounds)
		{
			for (const auto& area : areas)
			{
				double h = area.surface;
				if (std::abs(eye.z - h) < 1.0)
					return true;
				bool under = eye.z < h;
				// the part of the box past the surface, seen from the eye's side of it
				double low = under ? std::max(bounds.min.z, h + 1.0) : bounds.min.z, high = under ? bounds.max.z : std::min(bounds.max.z, h - 1.0);
				if (low > high)
					continue;
				// where each corner's line from the eye crosses the surface: a box's are a convex shape the squares meet or don't
				double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;
				for (int corner = 0; corner < 8; ++corner)
				{
					math::Vector3d p{corner & 1 ? bounds.max.x : bounds.min.x, corner & 2 ? bounds.max.y : bounds.min.y, corner & 4 ? high : low};
					double t = (h - eye.z) / (p.z - eye.z);
					double x = eye.x + (p.x - eye.x) * t, y = eye.y + (p.y - eye.y) * t;
					x0 = std::min(x0, x);
					y0 = std::min(y0, y);
					x1 = std::max(x1, x);
					y1 = std::max(y1, y);
				}
				if (x0 <= area.x1 && x1 >= area.x0 && y0 <= area.y1 && y1 >= area.y0)
					return true;
			}
			return false;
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
			ProfileTimer timer(ProfilePart::GroundMeshes);
			int made = 0;
			auto started = std::chrono::steady_clock::now();
			for (auto n : ground.requests)
			{
				auto& node = ground.nodes[static_cast<std::size_t>(n)];
				if (node.mesh)
					continue;
				if (made++ >= GroundMeshesPerFrame || (made > 1 && std::chrono::steady_clock::now() - started > GroundMeshTime))
					break;
				MakeGroundMesh(state, *context, *state.level, *state.graphics, node);
				MakeSeaMeshes(state, *context, *state.level, node);
				++timer.count;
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
				Virtual<void (*)(void*, void*)>(*context, layout.destroyStaticMeshSlot)(*context, node.mesh);
				Virtual<void (*)(void*)>(node.drawnMaterial, layout.materialReleaseSlot)(node.drawnMaterial);
				ReleaseWaters(*context, node);
				node.mesh = nullptr;
				node.drawnMaterial = nullptr;
				--ground.meshes;
			}
		}

		/// The asked for Drawn's meshes, LOD ones and the nearest first, for a few ms a frame. Past the budget the least
		/// recently drawn are let go
		void UpdateDrawn(State& state)
		{
			auto& graphics = *state.graphics;
			auto frame = graphics.ground.frame;
			auto& requests = graphics.drawnRequests;
			std::erase_if(requests, [&](std::uint32_t i) { return graphics.drawn[i].mesh || graphics.drawn[i].preparing; });
			auto distance = [&](std::uint32_t i) { return BoxDistance(graphics.eye, graphics.drawn[i].bounds); };
			std::ranges::sort(requests, [&](std::uint32_t a, std::uint32_t b) {
				const auto &first = graphics.drawn[a], &second = graphics.drawn[b];
				return first.lod != second.lod ? first.lod : distance(a) < distance(b);
			});
			// the first frames make all they're asked for, on this thread
			if (graphics.drawnFrames++ < 2)
			{
				for (auto i : requests)
				{
					graphics.drawn[i].preparing = true;
					graphics.prepared.push_back(Prepare(*state.level, graphics, i));
				}
				requests.clear();
			}
			if (graphics.worker)
			{
				graphics.worker->Want(requests);
				for (auto& prepared : graphics.worker->Take())
				{
					graphics.drawn[prepared.index].preparing = true;
					graphics.prepared.push_back(std::move(prepared));
				}
			}
			requests.clear();
			if (!graphics.prepared.empty())
			{
				RenderContext context(state.materials);
				if (!context)
					return;
				ProfileTimer timer(ProfilePart::DrawnMeshes);
				auto started = std::chrono::steady_clock::now();
				bool all = graphics.drawnFrames <= 2;
				std::size_t made = 0;
				for (; made < graphics.prepared.size(); ++made)
				{
					if (!all && timer.count > 0 && std::chrono::steady_clock::now() - started > DrawnMeshTime)
						break;
					const auto& prepared = graphics.prepared[made];
					// one not wanted lately waits until it's asked for again
					if (graphics.drawn[prepared.index].wanted + 2 < frame)
						graphics.drawn[prepared.index].preparing = false;
					else
					{
						MakeDrawnMesh(graphics, *context, prepared);
						++timer.count;
					}
				}
				graphics.prepared.erase(graphics.prepared.begin(), graphics.prepared.begin() + static_cast<std::ptrdiff_t>(made));
			}
			if (graphics.drawnVertices <= DrawnVerticesKept)
				return;
			RenderContext context(state.materials);
			if (!context)
				return;
			std::vector<std::uint32_t> held;
			for (std::uint32_t i = 0; i < graphics.drawn.size(); ++i)
			{
				if (graphics.drawn[i].mesh && graphics.drawn[i].used + 2 < frame)
					held.push_back(i);
			}
			std::ranges::sort(held, [&](std::uint32_t a, std::uint32_t b) { return graphics.drawn[a].used < graphics.drawn[b].used; });
			for (auto i : held)
			{
				if (graphics.drawnVertices <= DrawnVerticesKept * 3 / 4)
					break;
				auto& drawn = graphics.drawn[i];
				Virtual<void (*)(void*, void*)>(*context, layout.destroyStaticMeshSlot)(*context, drawn.mesh);
				drawn.mesh = nullptr;
				graphics.drawnVertices -= drawn.vertices;
			}
		}

		/// From the eye to the nearest of the map's drawn world, by its boxes, up to reach
		double Clearance(const State& state, const math::Vector3d& eye, double reach)
		{
			double nearest = reach;
			for (const auto& bounds : state.graphics->meshBounds)
				nearest = std::min(nearest, partition::DistanceTo(bounds, eye));
			for (const auto& bounds : state.graphics->propBounds)
				nearest = std::min(nearest, partition::DistanceTo(bounds, eye));
			for (const auto& sea : state.level->seas)
			{
				double dx = std::max({sea.areaMin[0] - eye.x, 0.0, eye.x - sea.areaMax[0]});
				double dy = std::max({sea.areaMin[1] - eye.y, 0.0, eye.y - sea.areaMax[1]});
				nearest = std::min(nearest, std::sqrt(dx * dx + dy * dy + (eye.z - sea.surface) * (eye.z - sea.surface)));
			}
			const auto& ground = state.graphics->ground;
			std::vector<std::int32_t> stack(ground.roots.begin(), ground.roots.end());
			while (!stack.empty())
			{
				const auto& node = ground.nodes[static_cast<std::size_t>(stack.back())];
				stack.pop_back();
				double distance = partition::DistanceTo(node.bounds, eye);
				if (distance >= nearest)
					continue;
				bool leaf = true;
				for (auto child : node.children)
				{
					if (child >= 0)
					{
						stack.push_back(child);
						leaf = false;
					}
				}
				if (leaf)
					nearest = distance;
			}
			return nearest;
		}

		/// A view's depth split: the projection that draws what's past DepthSplit (only in the view's first world lists),
		/// the view's own, and the plane nearer than the split, in the world for the material system and in clip space for
		/// the props
		struct DepthSplitView
		{
			std::optional<ViewMatrix> beyond;
			ViewMatrix projection{};
			std::array<float, 4> nearPlane{};
			std::array<float, 4> nearClip{};
			/// A point's depth in the view (its w), from where it is in the frame
			std::array<double, 4> depth{};
		};

		/// Nullopt for a view the split can't be made in: no perspective, or a far plane before the split
		std::optional<DepthSplitView> SplitDepth(State& state, void* c, const math::Vector3d& view)
		{
			DepthSplitView split;
			Virtual<void (*)(void*, int, ViewMatrix*)>(c, layout.getMatrixSlot)(c, MaterialProjection, &split.projection);
			const auto& p = split.projection.m;
			// m[2][2] = far / (near - far), m[2][3] = near * far / (near - far), m[3][2] = -1
			if (p[3][2] != -1.0f || p[2][2] == 0.0f || p[2][2] == -1.0f)
				return std::nullopt;
			double nearZ = static_cast<double>(p[2][3]) / p[2][2];
			double farZ = static_cast<double>(p[2][3]) / (p[2][2] + 1.0);
			if (!(nearZ > 0.0) || !(farZ > DepthSplit * 2.0) || nearZ >= DepthSplit)
				return std::nullopt;
			auto viewProjection = CurrentViewProjection();
			if (!viewProjection)
				return std::nullopt;
			// the view's depth of a point is the view-projection's last row with it
			const auto& m = *viewProjection;
			double length = std::sqrt(double(m[12]) * m[12] + double(m[13]) * m[13] + double(m[14]) * m[14]);
			if (!(length > 0.0))
				return std::nullopt;
			split.depth = {m[12], m[13], m[14], m[15]};
			split.nearPlane = {static_cast<float>(-m[12] / length), static_cast<float>(-m[13] / length), static_cast<float>(-m[14] / length),
				static_cast<float>((m[15] - DepthSplit) / length)};
			// in clip space: z over w at the split's depth or less
			double zAtSplit = (static_cast<double>(p[2][2]) * -DepthSplit + p[2][3]) / DepthSplit;
			split.nearClip = {0.0f, 0.0f, -1.0f, static_cast<float>(zAtSplit)};
			auto frame = state.graphics->ground.frame;
			if (frame != state.splitFrame || view != state.splitEye || !(split.projection == state.splitProjection))
			{
				state.splitFrame = frame;
				state.splitEye = view;
				state.splitProjection = split.projection;
				// a little nearer than the split, which the nearer part is cut at
				double from = DepthSplit * 0.98;
				auto beyond = split.projection;
				beyond.m[2][2] = static_cast<float>(farZ / (from - farZ));
				beyond.m[2][3] = static_cast<float>(from * farZ / (from - farZ));
				split.beyond = beyond;
			}
			return split;
		}

		/// Inverts a 4x4 matrix by Gauss-Jordan. False when it's singular
		bool Invert(const std::array<double, 16>& in, std::array<double, 16>& out)
		{
			double m[4][8];
			for (int r = 0; r < 4; ++r)
			{
				for (int c = 0; c < 4; ++c)
				{
					m[r][c] = in[static_cast<std::size_t>(r * 4 + c)];
					m[r][c + 4] = r == c ? 1.0 : 0.0;
				}
			}
			for (int c = 0; c < 4; ++c)
			{
				int pivot = c;
				for (int r = c + 1; r < 4; ++r)
				{
					if (std::abs(m[r][c]) > std::abs(m[pivot][c]))
						pivot = r;
				}
				if (std::abs(m[pivot][c]) < 1e-12)
					return false;
				std::swap(m[c], m[pivot]);
				double scale = 1.0 / m[c][c];
				for (double& value : m[c])
					value *= scale;
				for (int r = 0; r < 4; ++r)
				{
					if (r == c)
						continue;
					double factor = m[r][c];
					for (int k = 0; k < 8; ++k)
						m[r][k] -= factor * m[c][k];
				}
			}
			for (int r = 0; r < 4; ++r)
				for (int c = 0; c < 4; ++c)
					out[static_cast<std::size_t>(r * 4 + c)] = m[r][c + 4];
			return true;
		}

		/// What a world to texture matrix in the frame projects onto its texture, 0 to 1 deep: a box in the world
		std::optional<partition::Bounds> ProjectedBounds(const std::array<float, 16>& worldToTexture, const math::Vector3d& frame)
		{
			std::array<double, 16> m{}, inverse{};
			for (std::size_t k = 0; k < 16; ++k)
				m[k] = worldToTexture[k];
			if (!Invert(m, inverse))
				return std::nullopt;
			partition::Bounds box{{1e300, 1e300, 1e300}, {-1e300, -1e300, -1e300}};
			for (int corner = 0; corner < 8; ++corner)
			{
				// the corner's texture coordinates times w: x / w and y / w 0 or 1, z / w 0 or 1, w 1
				double p[4] = {corner & 1 ? 1.0 : 0.0, corner & 2 ? 1.0 : 0.0, corner & 4 ? 1.0 : 0.0, 1.0};
				double world[4] = {};
				for (int r = 0; r < 4; ++r)
					for (int c = 0; c < 4; ++c)
						world[r] += inverse[static_cast<std::size_t>(r * 4 + c)] * p[c];
				if (std::abs(world[3]) < 1e-12)
					return std::nullopt;
				for (std::size_t axis = 0; axis < 3; ++axis)
				{
					double at = world[axis] / world[3] + frame[axis];
					box.min[axis] = std::min(box.min[axis], at);
					box.max[axis] = std::max(box.max[axis], at);
				}
			}
			return box;
		}

		/// GMod's FlashlightState_t: 0x98 bytes as CShadowMgr::UpdateFlashlightState copies it (engine.dll 0x180151977 in
		/// 2026.09.17). Up to the shadow quality it's the SDK's, at the offsets ProjectedTexture's setters write (8 into
		/// the object, as SetNearZ writes +0x24 at client.dll 0x18010a204). Past it are GMod's orthographic projection and
		/// scissor, off when zero
		struct FlashlightState
		{
			float origin[3];
			float orientation[4];
			float nearZ;
			float farZ;
			float horizontalFov;
			float verticalFov;
			float quadraticAtten;
			float linearAtten;
			float constantAtten;
			float color[4];
			void* texture;
			int textureFrame;
			bool enableShadows;
			bool drawShadowFrustum;
			float shadowMapResolution;
			float shadowFilterSize;
			float shadowSlopeScaleDepthBias;
			float shadowDepthBias;
			float shadowJitterSeed;
			float shadowAtten;
			int shadowQuality;
			std::byte gmod[0x98 - 0x74];
		};
		static_assert(sizeof(FlashlightState) == 0x98 && offsetof(FlashlightState, nearZ) == 0x1c && offsetof(FlashlightState, texture) == 0x48 &&
			offsetof(FlashlightState, shadowFilterSize) == 0x5c && offsetof(FlashlightState, shadowQuality) == 0x70);

		/// A dynamic light's cookie: white with a black edge, so a face lights nothing past its own quarter of the view
		constexpr int CookieSize = 32;
		/// Its face's field of view: 90 degrees across the white
		double CookieFov()
		{
			return 2.0 * std::atan(0.5 / (0.5 - 1.0 / CookieSize)) * 180.0 / std::numbers::pi;
		}

		/// MIN_LIGHTING_VALUE, the least minlight the engine gives a dynamic light on the world
		constexpr float LeastMinLight = 20.0f / 256.0f;

		void* LightCookie(State& state)
		{
			if (state.cookie)
				return state.cookie;
			std::vector<std::byte> bits(static_cast<std::size_t>(CookieSize) * CookieSize * 4, std::byte{0});
			for (int y = 1; y + 1 < CookieSize; ++y)
			{
				for (int x = 1; x + 1 < CookieSize; ++x)
				{
					auto* texel = bits.data() + (static_cast<std::size_t>(y) * CookieSize + x) * 4;
					std::fill(texel, texel + 4, std::byte{0xff});
				}
			}
			state.cookie = Virtual<void* (*)(void*, const char*, const char*, int, int, int, int, int, std::byte*, int)>(state.materials,
				layout.createTextureFromBitsSlot)(state.materials, "_rt_gmx_light_cookie", "Other textures", CookieSize, CookieSize, 1, Rgba8888,
				static_cast<int>(bits.size()), bits.data(), TextureFlags | SingleCopyFlag);
			return state.cookie;
		}

		/// A face of a point light, or a spotlight: the state and its world to texture matrix, in the frame
		std::pair<FlashlightState, ViewMatrix> LightFace(const WorldLight& light, const math::Vector3d& origin, const math::Vector3d& forward,
			double fov, void* cookie)
		{
			FlashlightState state{};
			state.origin[0] = static_cast<float>(origin.x);
			state.origin[1] = static_cast<float>(origin.y);
			state.origin[2] = static_cast<float>(origin.z);
			state.orientation[3] = 1.0f;
			state.nearZ = 1.0f;
			state.farZ = static_cast<float>(light.radius);
			state.horizontalFov = state.verticalFov = static_cast<float>(fov);
			float minLight = std::max(light.minLight, LeastMinLight);
			state.constantAtten = -minLight;
			state.quadraticAtten = static_cast<float>(minLight * light.radius * light.radius);
			state.color[0] = light.color.x;
			state.color[1] = light.color.y;
			state.color[2] = light.color.z;
			state.texture = cookie;
			state.shadowMapResolution = 1024.0f;
			state.shadowFilterSize = 3.0f;

			// rows left, up and forward from the light (CClientShadowMgr::BuildWorldToShadowMatrix), then
			// MatrixBuildPerspective's: x and y negated, then shifted and halved into 0 to 1
			math::Vector3d up = std::abs(forward.z) < 0.9 ? math::Vector3d{0.0, 0.0, 1.0} : math::Vector3d{1.0, 0.0, 0.0};
			auto left = math::Normalized(math::Cross(up, forward));
			up = math::Cross(forward, left);
			double k = 1.0 / std::tan(fov * std::numbers::pi / 360.0);
			double n = state.nearZ, f = state.farZ;
			const math::Vector3d* rows[3] = {&left, &up, &forward};
			double view[3][4];
			for (int r = 0; r < 3; ++r)
			{
				view[r][0] = rows[r]->x;
				view[r][1] = rows[r]->y;
				view[r][2] = rows[r]->z;
				view[r][3] = -math::Dot(*rows[r], origin);
			}
			ViewMatrix out{};
			for (int c = 0; c < 4; ++c)
			{
				out.m[0][c] = static_cast<float>(-0.5 * k * view[0][c] + 0.5 * view[2][c]);
				out.m[1][c] = static_cast<float>(-0.5 * k * view[1][c] + 0.5 * view[2][c]);
				out.m[2][c] = static_cast<float>(f / (f - n) * view[2][c] + (c == 3 ? n * f / (n - f) : 0.0));
				out.m[3][c] = static_cast<float>(view[2][c]);
			}
			return {state, out};
		}

		/// The view's pixels a box in the world can cover, as SetScissorRect takes them. Nullopt for all of them
		std::optional<std::array<int, 4>> ScreenRect(void* c, const partition::Bounds& box, const math::Vector3d& frame)
		{
			auto viewProjection = CurrentViewProjection();
			if (!viewProjection)
				return std::nullopt;
			int x = 0, y = 0, width = 0, height = 0;
			Virtual<void (*)(void*, int&, int&, int&, int&)>(c, layout.getViewportSlot)(c, x, y, width, height);
			if (width <= 0 || height <= 0)
				return std::nullopt;
			const auto& m = *viewProjection;
			double left = 1.0, right = -1.0, top = 1.0, bottom = -1.0;
			for (int corner = 0; corner < 8; ++corner)
			{
				math::Vector3d p{corner & 1 ? box.max.x : box.min.x, corner & 2 ? box.max.y : box.min.y, corner & 4 ? box.max.z : box.min.z};
				p -= frame;
				double clip[4];
				for (int r = 0; r < 4; ++r)
					clip[r] = m[static_cast<std::size_t>(r * 4)] * p.x + m[static_cast<std::size_t>(r * 4 + 1)] * p.y +
						m[static_cast<std::size_t>(r * 4 + 2)] * p.z + m[static_cast<std::size_t>(r * 4 + 3)];
				// behind the eye, it can reach any pixel
				if (clip[3] <= 1e-3)
					return std::nullopt;
				left = std::min(left, clip[0] / clip[3]);
				right = std::max(right, clip[0] / clip[3]);
				bottom = std::min(bottom, clip[1] / clip[3]);
				top = std::max(top, clip[1] / clip[3]);
			}
			auto pixelX = [&](double ndc) { return x + static_cast<int>(std::floor((std::clamp(ndc, -1.0, 1.0) + 1.0) * 0.5 * width)); };
			auto pixelY = [&](double ndc) { return y + static_cast<int>(std::floor((1.0 - std::clamp(ndc, -1.0, 1.0)) * 0.5 * height)); };
			return std::array{pixelX(left), pixelY(top), pixelX(right) + 1, pixelY(bottom) + 1};
		}

		/// What the flashlights and dynamic lights reach, drawn again in flashlight mode, each light's pass scissored to
		/// where it can be seen
		void DrawLights(State& state, void* c, const math::Vector3d& frame, const math::Vector3d& eye,
			const std::function<bool(const partition::Bounds&)>& visible)
		{
			// what's behind a light's near plane is left out: the projection would mirror it back onto the cookie. From the
			// world to texture matrix's depth row, in the frame
			auto nearPlane = [](const float (&row)[4]) {
				double length = std::sqrt(double(row[0]) * row[0] + double(row[1]) * row[1] + double(row[2]) * row[2]);
				return std::array<float, 4>{static_cast<float>(row[0] / length), static_cast<float>(row[1] / length), static_cast<float>(row[2] / length),
					static_cast<float>(-row[3] / length)};
			};
			auto pass = [&](const partition::Bounds& reach, const std::array<float, 4>& clip, auto&& setState) {
				if (!visible(reach))
					return;
				auto within = [&](const partition::Bounds& bounds) { return partition::Overlaps(bounds, reach) && visible(bounds); };
				auto rect = ScreenRect(c, reach, frame);
				if (rect)
					Virtual<void (*)(void*, int, int, int, int, bool)>(c, layout.setScissorRectSlot)(c, (*rect)[0], (*rect)[1], (*rect)[2], (*rect)[3], true);
				bool clipping = Virtual<bool (*)(void*, bool)>(c, layout.enableClippingSlot)(c, true);
				Virtual<void (*)(void*, const float*)>(c, layout.pushCustomClipPlaneSlot)(c, clip.data());
				// a hair nearer, or with the extra clip plane it fights the surfaces it lights for their depth
				Virtual<void (*)(void*, float, float)>(c, layout.depthRangeSlot)(c, 0.0f, LightPassDepth);
				Virtual<void (*)(void*, bool)>(c, layout.setFlashlightModeSlot)(c, true);
				setState();
				Virtual<void (*)(void*, int)>(c, layout.matrixModeSlot)(c, MaterialModel);
				for (const auto& drawn : state.graphics->drawn)
				{
					if (drawn.translucent || !within(drawn.bounds) || !DrawnReady(*state.graphics, drawn))
						continue;
					Virtual<void (*)(void*, void*, void*)>(c, layout.bindSlot)(c, drawn.material, nullptr);
					BindLight(state, c, drawn.material, drawn.page);
					auto offset = drawn.corner - frame;
					Virtual<void (*)(void*)>(c, layout.pushMatrixSlot)(c);
					Virtual<void (*)(void*, float, float, float)>(c, layout.translateSlot)(c, static_cast<float>(offset.x), static_cast<float>(offset.y),
						static_cast<float>(offset.z));
					Virtual<void (*)(void*, int, int)>(drawn.mesh, DrawSlot)(drawn.mesh, -1, 0);
					Virtual<void (*)(void*)>(c, layout.popMatrixSlot)(c);
				}
				DrawGround(state, c, frame, eye, within);
				Virtual<void (*)(void*, bool)>(c, layout.setFlashlightModeSlot)(c, false);
				Virtual<void (*)(void*, float, float)>(c, layout.depthRangeSlot)(c, 0.0f, 1.0f);
				Virtual<void (*)(void*)>(c, layout.popCustomClipPlaneSlot)(c);
				Virtual<bool (*)(void*, bool)>(c, layout.enableClippingSlot)(c, clipping);
				if (rect)
					Virtual<void (*)(void*, int, int, int, int, bool)>(c, layout.setScissorRectSlot)(c, 0, 0, 0, 0, false);
			};

			for (const auto& [handle, shadow] : WorldShadows())
			{
				if (!shadow.flashlight || !shadow.enabled || !shadow.projections)
					continue;
				auto reach = ProjectedBounds(shadow.worldToTexture, shadow.frame);
				if (!reach)
					continue;
				// projected in the frame it was then
				float depth[4] = {shadow.worldToTexture[8], shadow.worldToTexture[9], shadow.worldToTexture[10], shadow.worldToTexture[11]};
				auto clip = nearPlane(depth);
				auto moved = shadow.frame - frame;
				clip[3] += static_cast<float>(clip[0] * moved.x + clip[1] * moved.y + clip[2] * moved.z);
				pass(*reach, clip, [&, handle] { SetFlashlightRenderState(handle); });
			}

			auto lights = ActiveWorldLights();
			if (lights.empty() || !LightCookie(state))
				return;
			for (const auto& light : lights)
			{
				auto origin = light.origin - frame;
				math::Vector3d extent{light.radius, light.radius, light.radius};
				partition::Bounds reach{light.origin - extent, light.origin + extent};
				auto face = [&](const math::Vector3d& forward, double fov) {
					auto [lightState, worldToTexture] = LightFace(light, origin, forward, fov, state.cookie);
					pass(reach, nearPlane(worldToTexture.m[2]), [&] {
						Virtual<void (*)(void*, const FlashlightState&, const ViewMatrix&, void*)>(c, layout.setFlashlightStateExSlot)(c, lightState,
							worldToTexture, nullptr);
					});
				};
				if (light.outerAngle > 0.0f)
				{
					face(math::Normalized(math::Vector3d(light.direction)), std::min(2.0 * light.outerAngle, 170.0));
					continue;
				}
				for (const auto& forward : {math::Vector3d{1, 0, 0}, math::Vector3d{-1, 0, 0}, math::Vector3d{0, 1, 0}, math::Vector3d{0, -1, 0},
						 math::Vector3d{0, 0, 1}, math::Vector3d{0, 0, -1}})
					face(forward, CookieFov());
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
			if (!(flags & (ReflectionPass | RefractionPass)))
			{
				state.view = ViewClearance{view.ToFloat(), Clearance(state, eye, ViewClearanceReach)};
				state.graphics->eye = eye;
				if (!state.seaSight || state.seaSight->frame != state.graphics->ground.frame || state.seaSight->eye != eye)
				{
					state.seaSight = State::SeaSight{eye, state.graphics->ground.frame, frustum.has_value(),
						frustum ? SeaNearView(state, *frustum, frame, eye) : std::vector<SeaArea>{}};
				}
			}
			// one side of the view's water, as the engine draws its own leaves
			std::optional<WaterSide> side;
			if (((flags & AboveWater) != 0) != ((flags & UnderWater) != 0))
			{
				if (auto water = SeaSeenFrom(view))
					side = WaterSide{water->height, (flags & AboveWater) != 0};
			}
			bool waterView = (flags & (ReflectionPass | RefractionPass)) != 0;
			// in the water's reflection and refraction, what shows through the seas the view saw. A reflection's eye is under
			// the surface
			const std::vector<SeaArea>* through = nullptr;
			if (waterView && side && state.seaSight && state.seaSight->known && state.seaSight->frame + 1 >= state.graphics->ground.frame)
			{
				const auto& sight = *state.seaSight;
				double surface = side->height + frame.z;
				double seenFrom = (flags & ReflectionPass) ? 2.0 * surface - eye.z : eye.z;
				bool eyeSide = (flags & ReflectionPass) == 0 || eye.z < surface;
				if (eyeSide && std::hypot(eye.x - sight.eye.x, eye.y - sight.eye.y) <= SeaSightMove && std::abs(seenFrom - sight.eye.z) <= SeaSightMove)
					through = &sight.areas;
			}
			// in a split view, the depths the section being drawn reaches
			double nearest = 0.0, farthest = std::numeric_limits<double>::infinity();
			std::optional<std::array<double, 4>> depth;
			std::function<bool(const partition::Bounds&)> visible = [&](const partition::Bounds& bounds) {
				if (side && (side->above ? bounds.max.z - frame.z < side->height : bounds.min.z - frame.z > side->height))
					return false;
				if (through && !SeenThroughSeas(*through, eye, bounds))
					return false;
				if (depth)
				{
					auto [from, to] = DepthRange(*depth, bounds.min - frame, bounds.max - frame);
					if (from > farthest || to < nearest)
						return false;
				}
				return !frustum || InView(*frustum, bounds.min - frame, bounds.max - frame);
			};
			Virtual<void (*)(void*, int)>(c, layout.matrixModeSlot)(c, MaterialModel);
			if (!state.writeZ)
			{
				state.writeZ = Virtual<void* (*)(void*, const char*, const char*, bool, const char*)>(state.materials, layout.findMaterialSlot)(state.materials,
					WriteZMaterial, "Other textures", true, nullptr);
				if (state.writeZ)
					Virtual<void (*)(void*)>(state.writeZ, layout.materialAddRefSlot)(state.writeZ);
			}
			void* bound = nullptr;
			auto draw = [&](const Drawn& drawn, bool depthOnly = false) {
				// depth only, a mesh needs its own material just for alpha testing
				auto* material = depthOnly && state.writeZ && !Virtual<bool (*)(void*)>(drawn.material, layout.isAlphaTestedSlot)(drawn.material) ? state.writeZ
																																			  : drawn.material;
				if (material != bound)
				{
					Virtual<void (*)(void*, void*, void*)>(c, layout.bindSlot)(c, material, nullptr);
					bound = material;
				}
				if (material == drawn.material)
					BindLight(state, c, drawn.material, drawn.page);
				auto offset = drawn.corner - frame;
				Virtual<void (*)(void*)>(c, layout.pushMatrixSlot)(c);
				Virtual<void (*)(void*, float, float, float)>(c, layout.translateSlot)(c, static_cast<float>(offset.x), static_cast<float>(offset.y),
					static_cast<float>(offset.z));
				Virtual<void (*)(void*, int, int)>(drawn.mesh, DrawSlot)(drawn.mesh, -1, 0);
				Virtual<void (*)(void*)>(c, layout.popMatrixSlot)(c);
			};
			bool meshes = !ProfileSkips(ProfilePart::Meshes);
			auto drawOpaque = [&](std::optional<std::array<float, 4>> propClip, bool depthOnly) {
				{
					ProfileTimer timer(ProfilePart::Meshes);
					auto drawSeen = [&](const Drawn& drawn) {
						if (visible(drawn.bounds) && DrawnReady(*state.graphics, drawn))
						{
							draw(drawn, depthOnly);
							++timer.count;
							if (Profiling())
								ProfileAdd(drawn.lod ? ProfilePart::LodTriangles : ProfilePart::TileTriangles, 0.0, drawn.triangles);
						}
					};
					if (meshes && !state.graphics->lod.empty())
						DrawLod(*state.level, *state.graphics, eye, LodScale() * (waterView ? WaterLodScale : depthOnly ? DepthLodScale : 1.0), visible,
								drawSeen);
					else if (meshes)
					{
						for (const auto& drawn : state.graphics->drawn)
						{
							if (!drawn.translucent)
								drawSeen(drawn);
						}
					}
				}
				{
					ProfileTimer timer(ProfilePart::Ground);
					if (!ProfileSkips(ProfilePart::Ground))
						DrawGround(state, c, frame, eye, visible);
					bound = nullptr;
				}
				{
					ProfileTimer timer(ProfilePart::Props);
					if (!ProfileSkips(ProfilePart::Props))
						DrawPropField(state.graphics->field, (flags & ReflectionPass) != 0, waterView, side, propClip, farthest, nearest, depthOnly);
				}
			};
			auto drawWorld = [&](bool waters, std::optional<std::array<float, 4>> propClip) {
				drawOpaque(propClip, false);
				{
					ProfileTimer timer(ProfilePart::Meshes);
					for (const auto& drawn : state.graphics->drawn)
					{
						if (meshes && drawn.translucent && visible(drawn.bounds) && DrawnReady(*state.graphics, drawn))
						{
							draw(drawn);
							++timer.count;
						}
					}
				}
				if (waters)
					DrawWaters(state, c, frame, eye);
			};
			// water's surface, not into its own reflection or refraction
			bool waters = (flags & WaterSurfacePass) && !waterView;
			// decals, shadows and lights, not in the water's views
			auto drawOver = [&] {
				if (waterView)
					return;
				{
					ProfileTimer timer(ProfilePart::Overlays);
					DrawWorldOverlays(c, frame, visible);
				}
				{
					ProfileTimer timer(ProfilePart::Details);
					DrawDetailObjects(frame, eye, visible);
				}
				ProfileTimer timer(ProfilePart::Lights);
				DrawLights(state, c, frame, eye, visible);
			};
			auto split = waterView ? std::nullopt : SplitDepth(state, c, view);
			if (!split)
			{
				drawWorld(waters, std::nullopt);
				drawOver();
				return;
			}
			depth = split->depth;
			if (split->beyond)
			{
				// what's past the split, the sea's surface with it, then the depth buffer for what's nearer
				Virtual<void (*)(void*, int)>(c, layout.matrixModeSlot)(c, MaterialProjection);
				Virtual<void (*)(void*, const ViewMatrix*)>(c, layout.loadMatrixSlot)(c, &*split->beyond);
				Virtual<void (*)(void*, int)>(c, layout.matrixModeSlot)(c, MaterialModel);
				nearest = DepthSplit * 0.98;
				drawWorld(true, std::nullopt);
				nearest = 0.0;
				Virtual<void (*)(void*, int)>(c, layout.matrixModeSlot)(c, MaterialProjection);
				Virtual<void (*)(void*, const ViewMatrix*)>(c, layout.loadMatrixSlot)(c, &split->projection);
				Virtual<void (*)(void*, int)>(c, layout.matrixModeSlot)(c, MaterialModel);
				Virtual<void (*)(void*, bool, bool, bool)>(c, layout.clearBuffersSlot)(c, false, true, false);
			}
			bool clipping = Virtual<bool (*)(void*, bool)>(c, layout.enableClippingSlot)(c, true);
			Virtual<void (*)(void*, const float*)>(c, layout.pushCustomClipPlaneSlot)(c, split->nearPlane.data());
			farthest = DepthSplit;
			drawWorld(waters, split->nearClip);
			drawOver();
			Virtual<void (*)(void*)>(c, layout.popCustomClipPlaneSlot)(c);
			Virtual<bool (*)(void*, bool)>(c, layout.enableClippingSlot)(c, clipping);
			if (split->beyond)
			{
				Virtual<void (*)(void*, bool, bool)>(c, layout.overrideColorWriteSlot)(c, true, false);
				Virtual<void (*)(void*, bool, bool)>(c, layout.overrideAlphaWriteSlot)(c, true, false);
				nearest = DepthSplit * 0.98;
				farthest = std::numeric_limits<double>::infinity();
				drawOpaque(std::nullopt, true);
				Virtual<void (*)(void*, bool, bool)>(c, layout.overrideAlphaWriteSlot)(c, false, true);
				Virtual<void (*)(void*, bool, bool)>(c, layout.overrideColorWriteSlot)(c, false, true);
			}
		}
	}

	std::expected<void, std::string> InstallLevelRenderer()
	{
		if (auto taken = TakeLayout(); !taken)
			return taken;
		FindFullbright(Current());
		level::SetLightRangeSource(&LightRangeNow);
		engine::OnWorldListsDrawn(&Draw);
		return {};
	}

	void UpdateLevelRenderer()
	{
		ProfileFrame();
		auto& state = Current();
		std::erase_if(state.releasedPages, [](void* page) {
			if (*reinterpret_cast<const int*>(static_cast<const std::byte*>(page) + layout.textureCountOffset) > 0)
				return false;
			Virtual<void (*)(void*)>(page, layout.textureDeleteIfUnreferencedSlot)(page);
			return true;
		});
		auto level = level::CurrentLevel();
		// the lightmap pages' render targets come back empty
		if (state.graphics && state.resets != platform::DeviceResets())
		{
			Log::Info("map {}: the device was reset, its graphics are made again", state.level ? state.level->name : "");
			Release(state);
			state.level = nullptr;
		}
		if (level == state.level)
		{
			UpdateGround(state);
			if (state.graphics && state.level)
				UpdateDrawn(state);
			return;
		}
		if (!state.materials)
		{
			state.materials = Interface("materialsystem.dll", MaterialSystemVersion);
			state.hardware = Interface("materialsystem.dll", HardwareConfigVersion);
			if (!state.materials)
				return;
		}
		Release(state);
		state.view.reset();
		state.seaSight.reset();
		state.level = level;
		if (level)
			Build(state, *level);
		// the engine set mat_fullbright for the unlit stub, a world with light turns it off
		state.firstDraw = state.graphics && level->light.Baked();
	}

	std::optional<ViewClearance> LastViewClearance()
	{
		return Current().view;
	}

	const level::LightLayout* CurrentLightLayout()
	{
		const auto& state = Current();
		return state.graphics ? &state.graphics->light : nullptr;
	}

	void BindLightPage(void* context, void* material, int page)
	{
		const auto& state = Current();
		if (state.graphics && page >= 0 && static_cast<std::size_t>(page) < state.graphics->pages.size())
			BindLight(state, context, material, page);
		else
			BindLight(state, context, material, NoPage);
	}

	int CurrentHdrType()
	{
		auto& state = Current();
		if (!state.hardware)
			state.hardware = Interface("materialsystem.dll", HardwareConfigVersion);
		return HdrType(state);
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

	bool SeaMaybeInView(const math::Vector3d& eye)
	{
		const auto& state = Current();
		if (!state.seaSight || !state.graphics)
			return true;
		const auto& sight = *state.seaSight;
		auto at = eye + engine::ClientFrame().value_or(math::Vector3d{});
		if (sight.frame + 1 < state.graphics->ground.frame || math::Length(at - sight.eye) > SeaSightMove)
			return true;
		return !sight.known || !sight.areas.empty();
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
}
