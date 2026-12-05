#include "gmx/engine/client_view_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/engine/map_bounds.h"
#include "gmx/engine/partition_binary.h"
#include "gmx/engine/trace_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"
#include "gmx/platform/rtti.h"
#include "gmx/world/world.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>
#include <windows.h>

namespace gmx::engine
{
	namespace
	{
		// ISpatialQuery: LeafCount, EnumerateLeavesAtPoint, InBox, InSphere, AlongRay
		constexpr int LeavesAtPointSlot = 1;
		constexpr int LeavesInBoxSlot = 2;
		constexpr int LeavesInSphereSlot = 3;
		constexpr int LeavesAlongRaySlot = 4;
		// EnumerateLeavesAtPoint: CM_PointLeafnum(point), then the enumerator
		constexpr const char* AtPointPattern = "48 89 5C 24 08 57 48 83 EC 20 48 8B CA 49 8B D9 49 8B F8 E8";
		constexpr const char* InBoxPattern = "48 81 EC B8 00 00 00 48 83 3D ?? ?? ?? ?? 00 75 0A 32 C0";
		constexpr const char* InSpherePattern = "48 83 EC 68 F3 0F 10 1A 41 B8 07 00 00 00";
		constexpr const char* AlongRayPattern = "48 8B C4 48 83 EC 68 80 7A 41 00";

		// CRender (g_EngineRenderer): BuildWorldLists, DrawWorldLists
		constexpr int BuildWorldListsSlot = 7;
		constexpr int ViewOriginSlot = 9;
		constexpr int DrawWorldListsSlot = 8;
		constexpr const char* BuildWorldListsPattern = "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 0F B6 7C 24 78";
		constexpr const char* DrawWorldListsPattern = "4C 8B 4C 24 28 48 8B CA 41 8B D0 0F 28 D3 E9";

		// R_RecursiveWorldNode (0x1800f7210 in 2026.09.17) culling a node: R_CullNode(&g_Frustum, node, &clipFlags)
		constexpr const char* FrustumPattern = "4C 8D 84 24 80 00 00 00 48 8B D3 48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 84 C0 0F 85";
		constexpr std::size_t FrustumDisplacement = 14;
		// Frustum_t: six cplane_t, each its normal then its distance
		constexpr int FrustumPlanes = 6;
		constexpr std::ptrdiff_t PlaneSize = 0x14;
		constexpr std::ptrdiff_t PlaneDistance = 0xC;

		// IMaterialSystem::GetRenderContext; IMatRenderContext's AddRef, Release, MatrixMode, PushMatrix, PopMatrix,
		// Translate (R_DrawWorldLists uses them, 0x1800fdc90 in 2026.09.17)
		constexpr const char* MaterialSystemVersion = "VMaterialSystem080";
		constexpr int GetRenderContextSlot = 98;
		constexpr int AddRefSlot = 0;
		constexpr int ReleaseSlot = 1;
		constexpr int MatrixModeSlot = 18;
		constexpr int PushMatrixSlot = 19;
		constexpr int PopMatrixSlot = 20;
		constexpr int TranslateSlot = 34;
		constexpr int MaterialModel = 10;

		// Map_VisSetup(worldmodel, count, origins, forceNoVis, flags) (0x1801e9b70 in 2026.09.17), and in it the loop over
		// the origins: CM_PointLeafnum(origin), then its contents and cluster
		constexpr const char* VisSetupPattern = "44 88 4C 24 20 56 41 54 41 55 41 56 41 57 48 83 EC 20 4C 8B 74 24 70 B8";
		constexpr const char* VisSetupLeafPattern = "48 63 C6 48 8D 0C 40 49 8D 0C 8F E8";
		constexpr std::size_t VisSetupReach = 0x100;

		// CVRenderView::GetVisibleFogVolume(eye, info), forwarding to the renderer's (0x1800f6a40 in 2026.09.17)
		constexpr int GetVisibleFogVolumeSlot = 10;
		constexpr const char* GetVisibleFogVolumePattern = "48 8B CA 49 8B D0 E9";
		// CVRenderView::SetFogVolumeState(fogVolume, useHeightFog), forwarding to R_SetFogVolumeState (0x1800f77d0 in
		// 2026.09.17)
		constexpr int SetFogVolumeStateSlot = 30;
		constexpr const char* SetFogVolumeStatePattern = "8B CA 41 0F B6 D0 E9";
		// CVRenderView::DoesBoxIntersectWaterVolume(mins, maxs, leafWaterDataID) (0x180152a80 in 2026.09.17)
		constexpr int BoxInWaterSlot = 34;
		constexpr const char* BoxInWaterPattern = "48 83 EC 38 48 8B 05 ?? ?? ?? ?? 45 33 DB 44 89 4C 24 44";
		// VisibleFogVolumeInfo_t: fog volume, its leaf, eye in it, distance to it, its height, its material (filled in by
		// R_GetVisibleFogVolume, 0x1800f6a40 in 2026.09.17)
		constexpr std::ptrdiff_t FogInfoVolume = 0x0;
		constexpr std::ptrdiff_t FogInfoLeaf = 0x4;
		constexpr std::ptrdiff_t FogInfoEyeIn = 0x8;
		constexpr std::ptrdiff_t FogInfoDistance = 0xC;
		constexpr std::ptrdiff_t FogInfoHeight = 0x10;
		constexpr std::ptrdiff_t FogInfoMaterial = 0x18;
		/// The client's water is told to the engine from here on, past any map's own
		constexpr int ClientWaterBase = 0x4000;

		// CEngineClient::IsSkyboxVisibleFromPoint
		constexpr int SkyboxVisibleSlot = 92;
		constexpr const char* SkyboxVisiblePattern = "48 83 EC 28 48 8B 05 ?? ?? ?? ?? 80 78 49 01 74 ?? 48 8B CA E8";
		constexpr int Skybox3d = 1;
		constexpr int Skybox2d = 2;

		// WorldListInfo_t: view fog volume, leaf count, leaves (LeafIndex_t), their fog volumes (LeafFogVolume_t)
		constexpr std::ptrdiff_t InfoLeafCount = 0x4;
		constexpr std::ptrdiff_t InfoLeaves = 0x8;
		constexpr std::ptrdiff_t InfoLeafFog = 0x10;

		// Ray_t
		constexpr std::ptrdiff_t RayStart = 0x0;
		constexpr std::ptrdiff_t RayDelta = 0x10;
		constexpr std::ptrdiff_t RayExtents = 0x30;
		constexpr std::size_t RaySize = 0x50;

		// R_DrawWorldLists drawing the sky with DRAWWORLDLISTS_DRAW_SKYBOX only if the list saw sky
		constexpr const char* SkyVisiblePattern = "41 F6 C6 10 0F 84 ?? ?? ?? ?? 41 80 BC 24 ?? ?? ?? ?? 00";
		constexpr std::size_t SkyVisibleDisplacement = 14;
		// and then R_DrawSkyBox(zFar, 0x3f) (0x180101470 in 2026.09.17), called from two places right after
		constexpr const char* DrawSkyBoxPattern = "BA 3F 00 00 00 E8";
		constexpr std::size_t DrawSkyBoxReach = 0xA0;

		using PointLeafFn = int (*)(const float* point);
		using LeavesInBoxFn = bool (*)(void* self, const float* mins, const float* maxs, void* enumerator, std::intptr_t context);
		using LeavesInSphereFn = bool (*)(void* self, const float* center, float radius, void* enumerator, std::intptr_t context);
		using LeavesAlongRayFn = bool (*)(void* self, const std::byte* ray, void* enumerator, std::intptr_t context);
		using BuildWorldListsFn = void (*)(void* self, void* list, std::byte* info, int forceViewLeaf, const void* visData,
			bool shadowDepth, float* waterHeight);
		using DrawWorldListsFn = void (*)(void* self, void* list, unsigned long flags, float waterZAdjust, std::uintptr_t extra);
		using SkyboxVisibleFn = int (*)(void* self, const float* point);
		using SetFogVolumeStateFn = void (*)(int fogVolume, bool useHeightFog);
		using BoxInWaterFn = bool (*)(void* self, const float* mins, const float* maxs, int leafWaterDataID);
		using DrawSkyBoxFn = void (*)(float zFar, int faces);
		using InitFn = void (*)(void* self, const float* worldMin, const float* worldMax);
		using PointContentsFn = int (*)(const float* point, int headNode);
		using EnumerateLeafFn = bool (*)(void* enumerator, int leaf, std::intptr_t context);

		/// The lists handed back for one WorldListInfo_t, which the client reads for as long as it keeps that view
		struct LeafList
		{
			std::vector<std::uint16_t> leaves;
			std::vector<std::int16_t> fog;
		};

		struct State
		{
			std::vector<Detour> detours;
			PointLeafFn pointLeaf = nullptr;
			LeavesInBoxFn leavesInBox = nullptr;
			LeavesInSphereFn leavesInSphere = nullptr;
			LeavesAlongRayFn leavesAlongRay = nullptr;
			BuildWorldListsFn buildWorldLists = nullptr;
			DrawWorldListsFn drawWorldLists = nullptr;
			SkyboxVisibleFn skyboxVisible = nullptr;
			DrawSkyBoxFn drawSkyBox = nullptr;
			InitFn init = nullptr;
			PointContentsFn pointContents = nullptr;
			/// g_Frustum, what the world's nodes are culled against
			std::byte* frustum = nullptr;
			std::atomic<void*> materials = nullptr;
			using FogVolumeFn = void (*)(const float* eye, void* info);
			using VisSetupFn = void (*)(void* world, int count, const float* origins, bool forceNoVis, unsigned* flags);
			VisSetupFn visSetup = nullptr;
			FogVolumeFn fogVolume = nullptr;
			SetFogVolumeStateFn setFogVolumeState = nullptr;
			BoxInWaterFn boxInWater = nullptr;
			WaterQueries water;
			/// CWorldRenderList: whether sky is in view
			std::ptrdiff_t skyVisible = 0;
			/// The open leaf, -1 until found for this map
			std::atomic<int> openLeaf = -1;
			std::atomic<bool> searched = false;
			std::mutex mutex;
			std::unordered_map<const std::byte*, LeafList> lists;
			std::array<std::atomic<WorldListsDrawnFn>, 4> worldListsDrawn{};
		};

		State& Current()
		{
			static State state;
			return state;
		}

		void WorldListsDrawn(State& state, unsigned long flags, const math::Vector3d& view)
		{
			for (auto& slot : state.worldListsDrawn)
			{
				if (auto drawn = slot.load())
					drawn(flags, view);
			}
		}
	}

	void OnWorldListsDrawn(WorldListsDrawnFn drawn)
	{
		for (auto& slot : Current().worldListsDrawn)
		{
			WorldListsDrawnFn empty = nullptr;
			if (slot.load() == drawn || slot.compare_exchange_strong(empty, drawn))
				return;
		}
		Log::Error("view: no room for another world lists callback");
	}

	void SetWaterQueries(const WaterQueries& queries)
	{
		Current().water = queries;
	}

	std::optional<std::array<FrustumPlane, 6>> ViewFrustum()
	{
		const auto* frustum = Current().frustum;
		if (!frustum)
			return std::nullopt;
		std::array<FrustumPlane, FrustumPlanes> planes;
		for (int i = 0; i < FrustumPlanes; ++i)
		{
			const auto* plane = frustum + i * PlaneSize;
			std::memcpy(&planes[i].normal, plane, sizeof(float) * 3);
			std::memcpy(&planes[i].distance, plane + PlaneDistance, sizeof(float));
		}
		return planes;
	}

	namespace
	{

		math::Vector3d DoubleAt(const float* v)
		{
			return {v[0], v[1], v[2]};
		}

		bool IsZero(const math::Vector3d& v)
		{
			return v.x == 0.0 && v.y == 0.0 && v.z == 0.0;
		}

		/// The frame this thread's points are in, if they aren't world
		std::optional<math::Vector3d> Frame()
		{
			auto frame = FrameOrigin();
			if (frame && IsZero(*frame))
				return std::nullopt;
			return frame;
		}

		bool FullyInside(const partition::Bounds& box, const partition::Bounds& map)
		{
			return partition::Contains(map, box.min) && partition::Contains(map, box.max);
		}

		/// While the view's own leaf is asked for (what it sees, the world's lists, the water): the view is where it is, which
		/// outside the map is solid, as in stock. The open leaf is somewhere inside the map, with its own water and view
		thread_local bool stockLeaves = false;

		/// An empty leaf low in the map with sky over it, else any empty one. Points go to the BSP as world here
		int FindOpenLeaf()
		{
			auto& state = Current();
			auto map = MapBounds();
			if (!map)
				return -1;
			QueryFrame world(math::Vector3d{});
			// the stub's own leaves: on a GMX world every point is out in the open, which is what's being found
			stockLeaves = true;
			struct Restore
			{
				~Restore() { stockLeaves = false; }
			} restore;
			constexpr int Steps = 24;
			int anyEmpty = -1;
			auto size = map->max - map->min;
			for (int k = 1; k < Steps; ++k)
			{
				for (int j = 1; j < Steps; ++j)
				{
					for (int i = 1; i < Steps; ++i)
					{
						auto at = mirror::Narrow(map->min + math::Vector3d{size.x * i / Steps, size.y * j / Steps, size.z * k / Steps});
						float point[3] = {at.x, at.y, at.z};
						if (state.pointContents(point, 0) != 0)
							continue;
						int leaf = state.pointLeaf(point);
						if (anyEmpty < 0)
							anyEmpty = leaf;
						// it doesn't use its object
						if (state.skyboxVisible(nullptr, point) != 0)
						{
							Log::Info("client view: open space is leaf {} (at {:.0f} {:.0f} {:.0f})", leaf, at.x, at.y, at.z);
							return leaf;
						}
					}
				}
			}
			Log::Info("client view: open space is leaf {}, no sky found", anyEmpty);
			return anyEmpty;
		}

		int OpenLeaf()
		{
			auto& state = Current();
			int leaf = state.openLeaf.load();
			if (leaf >= 0 || state.searched.load())
				return leaf;
			std::scoped_lock lock(state.mutex);
			if (!state.searched.load())
			{
				state.openLeaf = FindOpenLeaf();
				state.searched = true;
			}
			return state.openLeaf.load();
		}

		bool EnumerateOpenLeaf(void* enumerator, std::intptr_t context)
		{
			int leaf = OpenLeaf();
			if (leaf < 0)
				return true;
			auto enumerate = *reinterpret_cast<EnumerateLeafFn*>(*reinterpret_cast<void**>(enumerator));
			return enumerate(enumerator, leaf, context);
		}

		int PointLeafHook(const float* point)
		{
			auto& state = Current();
			auto frame = FrameOrigin();
			if (!frame)
				return state.pointLeaf(point);
			auto world = DoubleAt(point) + *frame;
			if (!stockLeaves && InOpenSpace(world))
			{
				if (int leaf = OpenLeaf(); leaf >= 0)
					return leaf;
			}
			if (IsZero(*frame))
				return state.pointLeaf(point);
			auto at = mirror::Narrow(world);
			float moved[3] = {at.x, at.y, at.z};
			return state.pointLeaf(moved);
		}

		/// The world box asked about: inside the map it goes to the BSP, outside it's the open leaf
		template <class Original>
		bool EnumerateBox(const partition::Bounds& local, void* enumerator, std::intptr_t context, Original original)
		{
			auto frame = FrameOrigin();
			auto map = MapBounds();
			if (!frame || !map)
				return original(math::Vector3d{});
			partition::Bounds world{local.min + *frame, local.max + *frame};
			bool more = true;
			if (partition::Overlaps(world, *map))
				more = original(*frame);
			// a GMX world's own BSP is a stub sealed by sky walls: all of it is open space
			if (more && (world::CurrentWorld() || !FullyInside(world, *map)))
				more = EnumerateOpenLeaf(enumerator, context);
			return more;
		}

		bool LeavesInBoxHook(void* self, const float* mins, const float* maxs, void* enumerator, std::intptr_t context)
		{
			auto& state = Current();
			return EnumerateBox({DoubleAt(mins), DoubleAt(maxs)}, enumerator, context, [&](const math::Vector3d& frame) {
				if (IsZero(frame))
					return state.leavesInBox(self, mins, maxs, enumerator, context);
				auto lo = mirror::Narrow(DoubleAt(mins) + frame);
				auto hi = mirror::Narrow(DoubleAt(maxs) + frame);
				float a[3] = {lo.x, lo.y, lo.z};
				float b[3] = {hi.x, hi.y, hi.z};
				return state.leavesInBox(self, a, b, enumerator, context);
			});
		}

		bool LeavesInSphereHook(void* self, const float* center, float radius, void* enumerator, std::intptr_t context)
		{
			auto& state = Current();
			auto c = DoubleAt(center);
			math::Vector3d r{radius, radius, radius};
			return EnumerateBox({c - r, c + r}, enumerator, context, [&](const math::Vector3d& frame) {
				if (IsZero(frame))
					return state.leavesInSphere(self, center, radius, enumerator, context);
				auto at = mirror::Narrow(c + frame);
				float moved[3] = {at.x, at.y, at.z};
				return state.leavesInSphere(self, moved, radius, enumerator, context);
			});
		}

		bool LeavesAlongRayHook(void* self, const std::byte* ray, void* enumerator, std::intptr_t context)
		{
			auto& state = Current();
			auto start = DoubleAt(reinterpret_cast<const float*>(ray + RayStart));
			auto delta = DoubleAt(reinterpret_cast<const float*>(ray + RayDelta));
			auto extents = DoubleAt(reinterpret_cast<const float*>(ray + RayExtents));
			auto end = start + delta;
			math::Vector3d lo{std::min(start.x, end.x), std::min(start.y, end.y), std::min(start.z, end.z)};
			math::Vector3d hi{std::max(start.x, end.x), std::max(start.y, end.y), std::max(start.z, end.z)};
			return EnumerateBox({lo - extents, hi + extents}, enumerator, context, [&](const math::Vector3d& frame) {
				if (IsZero(frame))
					return state.leavesAlongRay(self, ray, enumerator, context);
				alignas(16) std::byte moved[RaySize];
				std::memcpy(moved, ray, RaySize);
				auto at = mirror::Narrow(start + frame);
				std::memcpy(moved + RayStart, &at, sizeof(at));
				return state.leavesAlongRay(self, moved, enumerator, context);
			});
		}

		template <class T>
		T Get(const std::byte* base, std::ptrdiff_t offset)
		{
			T value;
			std::memcpy(&value, base + offset, sizeof(T));
			return value;
		}

		template <class T>
		void Put(std::byte* base, std::ptrdiff_t offset, const T& value)
		{
			std::memcpy(base + offset, &value, sizeof(T));
		}

		float* ViewOriginOf(void* self)
		{
			using ViewOriginFn = const float* (*)(void* self);
			return const_cast<float*>((*reinterpret_cast<ViewOriginFn**>(self))[ViewOriginSlot](self));
		}

		/// The view's origin and g_Frustum in world space for as long as it lives, as the map's surfaces are
		class WorldView
		{
		public:
			WorldView(float* view, std::byte* frustum, const math::Vector3d& frame) : view_(view), frustum_(frustum)
			{
				std::memcpy(savedView_.data(), view_, sizeof(savedView_));
				auto moved = mirror::Narrow(DoubleAt(view_) + frame);
				std::memcpy(view_, &moved, sizeof(moved));
				for (int i = 0; frustum_ && i < FrustumPlanes; ++i)
				{
					auto* plane = frustum_ + i * PlaneSize;
					savedDistances_[i] = Get<float>(plane, PlaneDistance);
					Put(plane, PlaneDistance, static_cast<float>(savedDistances_[i] + math::Dot(DoubleAt(reinterpret_cast<const float*>(plane)), frame)));
				}
			}

			~WorldView()
			{
				std::memcpy(view_, savedView_.data(), sizeof(savedView_));
				for (int i = 0; frustum_ && i < FrustumPlanes; ++i)
					Put(frustum_ + i * PlaneSize, PlaneDistance, savedDistances_[i]);
			}

			WorldView(const WorldView&) = delete;
			WorldView& operator=(const WorldView&) = delete;

		private:
			float* view_;
			std::byte* frustum_;
			std::array<float, 3> savedView_{};
			std::array<float, FrustumPlanes> savedDistances_{};
		};

		void BuildWorldListsHook(void* self, void* list, std::byte* info, int forceViewLeaf, const void* visData, bool shadowDepth,
			float* waterHeight)
		{
			auto& state = Current();
			auto frame = ClientFrame();
			if (!frame)
				return state.buildWorldLists(self, list, info, forceViewLeaf, visData, shadowDepth, waterHeight);
			auto* view = ViewOriginOf(self);
			bool moved = !IsZero(*frame);
			bool outside = InOpenSpace(DoubleAt(view) + *frame);
			stockLeaves = true;
			if (moved)
			{
				WorldView world(view, state.frustum, *frame);
				QueryFrame absolute(math::Vector3d{});
				state.buildWorldLists(self, list, info, forceViewLeaf, visData, shadowDepth, waterHeight);
			}
			else
				state.buildWorldLists(self, list, info, forceViewLeaf, visData, shadowDepth, waterHeight);
			stockLeaves = false;
			if (!info)
				return;
			int open = OpenLeaf();
			if (open < 0)
				return;

			int count = Get<int>(info, InfoLeafCount);
			auto* leaves = Get<const std::uint16_t*>(info, InfoLeaves);
			auto* fog = Get<const std::int16_t*>(info, InfoLeafFog);
			// from inside a stock map it's stock, the 3D skybox's view included: that one is always inside.
			// A GMX world's BSP-insert is open all around, so what's out there is in view from inside it too
			if (!moved && !outside && !world::CurrentWorld())
				return;
			if (std::find(leaves, leaves + count, static_cast<std::uint16_t>(open)) != leaves + count)
				return;

			std::scoped_lock lock(state.mutex);
			auto& buffers = state.lists[info];
			auto& newLeaves = buffers.leaves;
			auto& newFog = buffers.fog;
			newLeaves.assign(leaves, leaves + count);
			newFog.assign(fog, fog + count);
			newLeaves.push_back(static_cast<std::uint16_t>(open));
			newFog.push_back(-1);
			Put<int>(info, InfoLeafCount, static_cast<int>(newLeaves.size()));
			Put(info, InfoLeaves, newLeaves.data());
			Put(info, InfoLeafFog, newFog.data());
		}

		/// The material system's render context, AddRef'd. Null before the material system is up
		void* RenderContext()
		{
			auto& state = Current();
			auto* materials = state.materials.load();
			if (!materials)
			{
				using CreateInterfaceFn = void* (*)(const char* name, int* code);
				auto* module = GetModuleHandleA("materialsystem.dll");
				auto create = module ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(module, "CreateInterface")) : nullptr;
				materials = create ? create(MaterialSystemVersion, nullptr) : nullptr;
				state.materials = materials;
			}
			if (!materials)
				return nullptr;
			using GetRenderContextFn = void* (*)(void* self);
			auto* context = (*reinterpret_cast<GetRenderContextFn**>(materials))[GetRenderContextSlot](materials);
			if (context)
			{
				using AddRefFn = int (*)(void* self);
				(*reinterpret_cast<AddRefFn**>(context))[AddRefSlot](context);
			}
			return context;
		}

		/// What DrawWorldListsHook moves the map's surfaces by while they draw
		thread_local std::optional<math::Vector3f> worldShift;

		void DrawWorldListsHook(void* self, void* list, unsigned long flags, float waterZAdjust, std::uintptr_t extra)
		{
			auto& state = Current();
			auto frame = ClientFrame();
			bool moved = frame && !IsZero(*frame);
			// it's the map's surfaces that say whether sky is in view, and there are none out here
			bool open = frame && InOpenSpace(DoubleAt(ViewOriginOf(self)) + *frame);
			if (open && list && state.skyVisible)
				*(static_cast<std::byte*>(list) + state.skyVisible) = std::byte{1};
			auto* context = moved ? RenderContext() : nullptr;
			if (!context)
			{
				state.drawWorldLists(self, list, flags, waterZAdjust, extra);
				WorldListsDrawn(state, flags, DoubleAt(ViewOriginOf(self)));
				return;
			}

			// the map's surfaces are in world space, the view in the frame's
			using ModeFn = void (*)(void* self, int mode);
			using MatrixFn = void (*)(void* self);
			using TranslateFn = void (*)(void* self, float x, float y, float z);
			auto vtable = *reinterpret_cast<void***>(context);
			auto offset = mirror::Narrow(-*frame);
			reinterpret_cast<ModeFn>(vtable[MatrixModeSlot])(context, MaterialModel);
			reinterpret_cast<MatrixFn>(vtable[PushMatrixSlot])(context);
			reinterpret_cast<TranslateFn>(vtable[TranslateSlot])(context, offset.x, offset.y, offset.z);
			worldShift = offset;
			state.drawWorldLists(self, list, flags, waterZAdjust, extra);
			worldShift.reset();
			reinterpret_cast<ModeFn>(vtable[MatrixModeSlot])(context, MaterialModel);
			reinterpret_cast<MatrixFn>(vtable[PopMatrixSlot])(context);
			using ReleaseFn = int (*)(void* self);
			reinterpret_cast<ReleaseFn>(vtable[ReleaseSlot])(context);
			WorldListsDrawn(state, flags, DoubleAt(ViewOriginOf(self)));
		}

		/// The sky is built around the view, in the frame's coordinates already. Undoes the map's move for it
		void DrawSkyBoxHook(float zFar, int faces)
		{
			auto& state = Current();
			auto* context = worldShift ? RenderContext() : nullptr;
			if (!context)
				return state.drawSkyBox(zFar, faces);
			using ModeFn = void (*)(void* self, int mode);
			using MatrixFn = void (*)(void* self);
			using TranslateFn = void (*)(void* self, float x, float y, float z);
			auto vtable = *reinterpret_cast<void***>(context);
			reinterpret_cast<ModeFn>(vtable[MatrixModeSlot])(context, MaterialModel);
			reinterpret_cast<MatrixFn>(vtable[PushMatrixSlot])(context);
			reinterpret_cast<TranslateFn>(vtable[TranslateSlot])(context, -worldShift->x, -worldShift->y, -worldShift->z);
			state.drawSkyBox(zFar, faces);
			reinterpret_cast<ModeFn>(vtable[MatrixModeSlot])(context, MaterialModel);
			reinterpret_cast<MatrixFn>(vtable[PopMatrixSlot])(context);
			using ReleaseFn = int (*)(void* self);
			reinterpret_cast<ReleaseFn>(vtable[ReleaseSlot])(context);
		}

		/// What the view sees of the map: the leaves its origins are really in decide
		void VisSetupHook(void* world, int count, const float* origins, bool forceNoVis, unsigned* flags)
		{
			auto& state = Current();
			stockLeaves = true;
			state.visSetup(world, count, origins, forceNoVis, flags);
			stockLeaves = false;
		}

		/// Which water the view is in or sees: the leaf it's really in decides, else the client's water
		void FogVolumeHook(const float* eye, void* info)
		{
			auto& state = Current();
			stockLeaves = true;
			state.fogVolume(eye, info);
			stockLeaves = false;
			auto* out = static_cast<std::byte*>(info);
			ViewWater water;
			if (Get<int>(out, FogInfoVolume) != -1 || !state.water.seen || !state.water.seen(DoubleAt(eye), water))
				return;
			Put<int>(out, FogInfoVolume, ClientWaterBase + water.id);
			Put<int>(out, FogInfoLeaf, OpenLeaf());
			Put<bool>(out, FogInfoEyeIn, water.eyeIn);
			Put<float>(out, FogInfoDistance, water.distance);
			Put<float>(out, FogInfoHeight, water.height);
			Put<void*>(out, FogInfoMaterial, water.material);
		}

		void SetFogVolumeStateHook(int fogVolume, bool useHeightFog)
		{
			auto& state = Current();
			if (fogVolume < ClientWaterBase || !state.water.setFog)
				return state.setFogVolumeState(fogVolume, useHeightFog);
			state.water.setFog(fogVolume - ClientWaterBase, useHeightFog);
		}

		bool BoxInWaterHook(void* self, const float* mins, const float* maxs, int leafWaterDataID)
		{
			auto& state = Current();
			if (leafWaterDataID < ClientWaterBase || !state.water.boxIn)
				return state.boxInWater(self, mins, maxs, leafWaterDataID);
			return state.water.boxIn(leafWaterDataID - ClientWaterBase, DoubleAt(mins), DoubleAt(maxs));
		}

		int SkyboxVisibleHook(void* self, const float* point)
		{
			auto& state = Current();
			auto frame = ClientFrame();
			// the map's leaves out there are solid and see no sky
			if (frame && !stockLeaves && InOpenSpace(DoubleAt(point) + *frame))
				return Skybox2d;
			int visible = state.skyboxVisible(self, point);
			if (!frame || visible != Skybox3d)
				return visible;
			// the 3D skybox would draw the open space too, at its scale
			if (!IsZero(*frame))
				return Skybox2d;
			return visible;
		}

		void InitHook(void* self, const float* worldMin, const float* worldMax)
		{
			auto& state = Current();
			state.init(self, worldMin, worldMax);
			SetMapBounds({DoubleAt(worldMin), DoubleAt(worldMax)});
			state.openLeaf = -1;
			state.searched = false;
		}

		std::expected<std::uintptr_t, std::string> Slot(const std::uintptr_t* vtable, int slot, const char* pattern, const char* what)
		{
			auto function = vtable[slot];
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(signature.error());
			if (!signature->MatchesStartOf({reinterpret_cast<const std::byte*>(function), 0x40}))
				return std::unexpected(std::format("{} doesn't look as expected", what));
			return function;
		}
	}

	std::expected<ClientViewSites, std::string> ClientViewSites::Locate(const ModuleImage& image)
	{
		ClientViewSites sites;
		auto tree = platform::FindVTable(image, "CEngineBSPTree");
		if (!tree)
			return std::unexpected(tree.error());
		auto atPoint = Slot(*tree, LeavesAtPointSlot, AtPointPattern, "CEngineBSPTree::EnumerateLeavesAtPoint");
		if (!atPoint)
			return std::unexpected(atPoint.error());
		auto pointLeaf = CallTarget(*atPoint + Signature::Parse(AtPointPattern)->Size() - 1);
		if (!pointLeaf)
			return std::unexpected(pointLeaf.error());
		sites.pointLeaf = *pointLeaf;

		for (auto [slot, pattern, what, out] : {
				 std::tuple{LeavesInBoxSlot, InBoxPattern, "CEngineBSPTree::EnumerateLeavesInBox", &sites.leavesInBox},
				 std::tuple{LeavesInSphereSlot, InSpherePattern, "CEngineBSPTree::EnumerateLeavesInSphere", &sites.leavesInSphere},
				 std::tuple{LeavesAlongRaySlot, AlongRayPattern, "CEngineBSPTree::EnumerateLeavesAlongRay", &sites.leavesAlongRay},
			 })
		{
			auto found = Slot(*tree, slot, pattern, what);
			if (!found)
				return std::unexpected(found.error());
			*out = *found;
		}

		auto render = platform::FindVTable(image, "CRender");
		if (!render)
			return std::unexpected(render.error());
		auto build = Slot(*render, BuildWorldListsSlot, BuildWorldListsPattern, "CRender::BuildWorldLists");
		auto draw = Slot(*render, DrawWorldListsSlot, DrawWorldListsPattern, "CRender::DrawWorldLists");
		if (!build)
			return std::unexpected(build.error());
		if (!draw)
			return std::unexpected(draw.error());
		sites.buildWorldLists = *build;
		sites.drawWorldLists = *draw;

		auto visSetup = Signature::Parse(VisSetupPattern);
		auto visLeaf = Signature::Parse(VisSetupLeafPattern);
		if (!visSetup || !visLeaf)
			return std::unexpected("Map_VisSetup signatures don't parse");
		auto visAt = visSetup->FindUnique(image.code);
		if (!visAt)
			return std::unexpected(std::format("Map_VisSetup: {}", visAt.error()));
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
		auto leafAt = visLeaf->FindUnique({image.code.data() + *visAt, VisSetupReach});
		if (!leafAt || CallTarget(code + *visAt + *leafAt + visLeaf->Size() - 1).value_or(0) != sites.pointLeaf)
			return std::unexpected("Map_VisSetup doesn't look up its origins' leaves as expected");
		sites.visSetup = code + *visAt;

		auto renderView = platform::FindVTable(image, "CVRenderView");
		if (!renderView)
			return std::unexpected(renderView.error());
		auto fogForward = Slot(*renderView, GetVisibleFogVolumeSlot, GetVisibleFogVolumePattern, "CVRenderView::GetVisibleFogVolume");
		if (!fogForward)
			return std::unexpected(fogForward.error());
		sites.fogVolume = RelativeTarget(*fogForward + Signature::Parse(GetVisibleFogVolumePattern)->Size());
		auto fogState = Slot(*renderView, SetFogVolumeStateSlot, SetFogVolumeStatePattern, "CVRenderView::SetFogVolumeState");
		if (!fogState)
			return std::unexpected(fogState.error());
		sites.setFogVolumeState = RelativeTarget(*fogState + Signature::Parse(SetFogVolumeStatePattern)->Size());
		auto boxInWater = Slot(*renderView, BoxInWaterSlot, BoxInWaterPattern, "CVRenderView::DoesBoxIntersectWaterVolume");
		if (!boxInWater)
			return std::unexpected(boxInWater.error());
		sites.boxInWater = *boxInWater;

		auto client = platform::FindVTable(image, "CEngineClient");
		if (!client)
			return std::unexpected(client.error());
		auto skybox = Slot(*client, SkyboxVisibleSlot, SkyboxVisiblePattern, "CEngineClient::IsSkyboxVisibleFromPoint");
		if (!skybox)
			return std::unexpected(skybox.error());
		sites.skyboxVisible = *skybox;

		auto partition = PartitionBinary::Find(image);
		if (!partition)
			return std::unexpected(partition.error());
		sites.partitionInit = partition->init;

		auto traces = TraceSites::Locate(image);
		if (!traces)
			return std::unexpected(traces.error());
		sites.pointContents = traces->pointContents;

		auto skyPattern = Signature::Parse(SkyVisiblePattern);
		if (!skyPattern)
			return std::unexpected(skyPattern.error());
		auto sky = skyPattern->FindUnique(image.code);
		if (!sky)
			return std::unexpected(std::format("R_DrawWorldLists' sky test: {}", sky.error()));
		sites.skyVisible = ReadAt<std::int32_t>(reinterpret_cast<std::uintptr_t>(image.code.data()) + *sky + SkyVisibleDisplacement);

		auto drawSkyPattern = Signature::Parse(DrawSkyBoxPattern);
		if (!drawSkyPattern)
			return std::unexpected(drawSkyPattern.error());
		auto skyCode = reinterpret_cast<std::uintptr_t>(image.code.data()) + *sky;
		auto skyReach = std::min(DrawSkyBoxReach, image.code.size() - *sky);
		for (auto at : drawSkyPattern->FindAll({image.code.data() + *sky, skyReach}))
		{
			auto target = CallTarget(skyCode + at + drawSkyPattern->Size() - 1);
			if (!target || (sites.drawSkyBox && *target != sites.drawSkyBox))
				return std::unexpected("R_DrawWorldLists doesn't draw the sky as expected");
			sites.drawSkyBox = *target;
		}
		if (!sites.drawSkyBox)
			return std::unexpected("R_DrawWorldLists' R_DrawSkyBox not found");

		auto frustumPattern = Signature::Parse(FrustumPattern);
		if (!frustumPattern)
			return std::unexpected(frustumPattern.error());
		auto frustum = frustumPattern->FindUnique(image.code);
		if (!frustum)
			return std::unexpected(std::format("R_RecursiveWorldNode's frustum: {}", frustum.error()));
		sites.frustum = RelativeTarget(reinterpret_cast<std::uintptr_t>(image.code.data()) + *frustum + FrustumDisplacement);
		return sites;
	}

	std::expected<void, std::string> ClientViewPatch::Apply(const ModuleImage& image)
	{
		auto sites = ClientViewSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto& state = Current();
		state.skyVisible = sites->skyVisible;
		state.frustum = reinterpret_cast<std::byte*>(sites->frustum);
		// through the trace patch's hook, which leaves a thread frame at the origin alone
		state.pointContents = reinterpret_cast<PointContentsFn>(sites->pointContents);

		auto hook = [&](std::uintptr_t target, void* replacement, void** original) -> std::expected<void, std::string> {
			auto detour = Detour::Create(reinterpret_cast<void*>(target), replacement);
			if (!detour)
				return std::unexpected(detour.error());
			*original = detour->Original<void*>();
			state.detours.push_back(std::move(*detour));
			return {};
		};
		for (auto hooked : {
				 hook(sites->pointLeaf, reinterpret_cast<void*>(&PointLeafHook), reinterpret_cast<void**>(&state.pointLeaf)),
				 hook(sites->leavesInBox, reinterpret_cast<void*>(&LeavesInBoxHook), reinterpret_cast<void**>(&state.leavesInBox)),
				 hook(sites->leavesInSphere, reinterpret_cast<void*>(&LeavesInSphereHook), reinterpret_cast<void**>(&state.leavesInSphere)),
				 hook(sites->leavesAlongRay, reinterpret_cast<void*>(&LeavesAlongRayHook), reinterpret_cast<void**>(&state.leavesAlongRay)),
				 hook(sites->buildWorldLists, reinterpret_cast<void*>(&BuildWorldListsHook), reinterpret_cast<void**>(&state.buildWorldLists)),
				 hook(sites->drawWorldLists, reinterpret_cast<void*>(&DrawWorldListsHook), reinterpret_cast<void**>(&state.drawWorldLists)),
				 hook(sites->skyboxVisible, reinterpret_cast<void*>(&SkyboxVisibleHook), reinterpret_cast<void**>(&state.skyboxVisible)),
				 hook(sites->drawSkyBox, reinterpret_cast<void*>(&DrawSkyBoxHook), reinterpret_cast<void**>(&state.drawSkyBox)),
				 hook(sites->fogVolume, reinterpret_cast<void*>(&FogVolumeHook), reinterpret_cast<void**>(&state.fogVolume)),
				 hook(sites->setFogVolumeState, reinterpret_cast<void*>(&SetFogVolumeStateHook), reinterpret_cast<void**>(&state.setFogVolumeState)),
				 hook(sites->boxInWater, reinterpret_cast<void*>(&BoxInWaterHook), reinterpret_cast<void**>(&state.boxInWater)),
				 hook(sites->visSetup, reinterpret_cast<void*>(&VisSetupHook), reinterpret_cast<void**>(&state.visSetup)),
				 hook(sites->partitionInit, reinterpret_cast<void*>(&InitHook), reinterpret_cast<void**>(&state.init)),
			 })
		{
			if (!hooked)
			{
				state.detours.clear();
				return hooked;
			}
		}
		for (auto& detour : state.detours)
		{
			if (auto enabled = detour.Enable(); !enabled)
			{
				state.detours.clear();
				return enabled;
			}
		}
		return {};
	}
}
