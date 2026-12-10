#include "gmx/engine/client_view_patch.h"

#include "gmx/engine/client_view_sites.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/map_bounds.h"
#include "gmx/engine/partition_binary.h"
#include "gmx/engine/partition_patch.h"
#include "gmx/engine/trace_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>
#include <windows.h>

namespace gmx::engine
{
	namespace
	{
		// Frustum_t's planes
		constexpr int FrustumPlanes = 6;

		// IMaterialSystem's interface, and IMatRenderContext's MATERIAL_MODEL
		constexpr const char* MaterialSystemVersion = "VMaterialSystem080";
		constexpr int MaterialModel = 10;

		/// How far into Map_VisSetup its origins' leaves are looked up
		constexpr std::size_t VisSetupReach = 0x100;

		/// The client's water is told to the engine from here on, past any map's own
		constexpr int ClientWaterBase = 0x4000;

		// CEngineClient::IsSkyboxVisibleFromPoint's answers
		constexpr int Skybox3d = 1;
		constexpr int Skybox2d = 2;

		/// Ray_t's size, for a moved copy of one
		constexpr std::size_t RaySize = 0x50;

		/// How far past R_DrawWorldLists' sky test its R_DrawSkyBox calls are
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
		using PointContentsFn = int (*)(const float* point, int headNode);
		using EnumerateLeafFn = bool (*)(void* enumerator, int leaf, std::intptr_t context);

		/// The lists handed back for one WorldListInfo_t, which the client reads for as long as it keeps that view
		struct LeafList
		{
			std::vector<std::uint16_t> leaves;
			std::vector<std::int16_t> fog;
		};

		/// The game's numbers the hooks use (client_view_sites.h), for this build
		struct Layout
		{
			int viewOriginSlot = 0;
			std::ptrdiff_t planeSize = 0;
			std::ptrdiff_t planeDistance = 0;
			int getRenderContextSlot = 0;
			int addRefSlot = 0;
			int releaseSlot = 0;
			int matrixModeSlot = 0;
			int pushMatrixSlot = 0;
			int popMatrixSlot = 0;
			int translateSlot = 0;
			std::ptrdiff_t fogInfoVolume = 0;
			std::ptrdiff_t fogInfoLeaf = 0;
			std::ptrdiff_t fogInfoEyeIn = 0;
			std::ptrdiff_t fogInfoDistance = 0;
			std::ptrdiff_t fogInfoHeight = 0;
			std::ptrdiff_t fogInfoMaterial = 0;
			std::ptrdiff_t infoLeafCount = 0;
			std::ptrdiff_t infoLeaves = 0;
			std::ptrdiff_t infoLeafFog = 0;
			std::ptrdiff_t rayStart = 0;
			std::ptrdiff_t rayDelta = 0;
			std::ptrdiff_t rayExtents = 0;
		};

		std::expected<Layout, std::string> ResolveLayout()
		{
			Layout layout;
			std::string missing;
			auto take = [&missing](const auto& value, auto& into) {
				if (auto got = value.Get())
					into = *got;
				else if (missing.empty())
					missing = got.error();
			};
			take(sites::RenderViewOriginSlot, layout.viewOriginSlot);
			take(sites::FrustumPlaneSize, layout.planeSize);
			take(sites::FrustumPlaneDistance, layout.planeDistance);
			take(sites::GetRenderContextSlot, layout.getRenderContextSlot);
			take(sites::RenderContextAddRefSlot, layout.addRefSlot);
			take(sites::RenderContextReleaseSlot, layout.releaseSlot);
			take(sites::MatrixModeSlot, layout.matrixModeSlot);
			take(sites::PushMatrixSlot, layout.pushMatrixSlot);
			take(sites::PopMatrixSlot, layout.popMatrixSlot);
			take(sites::TranslateSlot, layout.translateSlot);
			take(sites::FogInfoVolume, layout.fogInfoVolume);
			take(sites::FogInfoLeaf, layout.fogInfoLeaf);
			take(sites::FogInfoEyeIn, layout.fogInfoEyeIn);
			take(sites::FogInfoDistance, layout.fogInfoDistance);
			take(sites::FogInfoHeight, layout.fogInfoHeight);
			take(sites::FogInfoMaterial, layout.fogInfoMaterial);
			take(sites::WorldListLeafCount, layout.infoLeafCount);
			take(sites::WorldListLeaves, layout.infoLeaves);
			take(sites::WorldListLeafFog, layout.infoLeafFog);
			take(sites::LeafRayStart, layout.rayStart);
			take(sites::LeafRayDelta, layout.rayDelta);
			take(sites::LeafRayExtents, layout.rayExtents);
			if (!missing.empty())
				return std::unexpected(missing);
			return layout;
		}

		struct State
		{
			Layout layout;
			std::vector<Detour> detours;
			PointLeafFn pointLeaf = nullptr;
			LeavesInBoxFn leavesInBox = nullptr;
			LeavesInSphereFn leavesInSphere = nullptr;
			LeavesAlongRayFn leavesAlongRay = nullptr;
			BuildWorldListsFn buildWorldLists = nullptr;
			DrawWorldListsFn drawWorldLists = nullptr;
			SkyboxVisibleFn skyboxVisible = nullptr;
			DrawSkyBoxFn drawSkyBox = nullptr;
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
		const auto& state = Current();
		const auto* frustum = state.frustum;
		if (!frustum)
			return std::nullopt;
		std::array<FrustumPlane, FrustumPlanes> planes;
		for (int i = 0; i < FrustumPlanes; ++i)
		{
			const auto* plane = frustum + i * state.layout.planeSize;
			std::memcpy(&planes[i].normal, plane, sizeof(float) * 3);
			std::memcpy(&planes[i].distance, plane + state.layout.planeDistance, sizeof(float));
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
			// the map's own leaves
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
			if (more && !FullyInside(world, *map))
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
			const auto& layout = state.layout;
			auto start = DoubleAt(reinterpret_cast<const float*>(ray + layout.rayStart));
			auto delta = DoubleAt(reinterpret_cast<const float*>(ray + layout.rayDelta));
			auto extents = DoubleAt(reinterpret_cast<const float*>(ray + layout.rayExtents));
			auto end = start + delta;
			math::Vector3d lo{std::min(start.x, end.x), std::min(start.y, end.y), std::min(start.z, end.z)};
			math::Vector3d hi{std::max(start.x, end.x), std::max(start.y, end.y), std::max(start.z, end.z)};
			return EnumerateBox({lo - extents, hi + extents}, enumerator, context, [&](const math::Vector3d& frame) {
				if (IsZero(frame))
					return state.leavesAlongRay(self, ray, enumerator, context);
				alignas(16) std::byte moved[RaySize];
				std::memcpy(moved, ray, RaySize);
				auto at = mirror::Narrow(start + frame);
				std::memcpy(moved + layout.rayStart, &at, sizeof(at));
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
			return const_cast<float*>((*reinterpret_cast<ViewOriginFn**>(self))[Current().layout.viewOriginSlot](self));
		}

		/// The view's origin and g_Frustum in world space for as long as it lives, as the map's surfaces are
		class WorldView
		{
		public:
			WorldView(float* view, std::byte* frustum, const math::Vector3d& frame)
				: view_(view), frustum_(frustum), planeSize_(Current().layout.planeSize), planeDistance_(Current().layout.planeDistance)
			{
				std::memcpy(savedView_.data(), view_, sizeof(savedView_));
				auto moved = mirror::Narrow(DoubleAt(view_) + frame);
				std::memcpy(view_, &moved, sizeof(moved));
				for (int i = 0; frustum_ && i < FrustumPlanes; ++i)
				{
					auto* plane = frustum_ + i * planeSize_;
					savedDistances_[i] = Get<float>(plane, planeDistance_);
					Put(plane, planeDistance_, static_cast<float>(savedDistances_[i] + math::Dot(DoubleAt(reinterpret_cast<const float*>(plane)), frame)));
				}
			}

			~WorldView()
			{
				std::memcpy(view_, savedView_.data(), sizeof(savedView_));
				for (int i = 0; frustum_ && i < FrustumPlanes; ++i)
					Put(frustum_ + i * planeSize_, planeDistance_, savedDistances_[i]);
			}

			WorldView(const WorldView&) = delete;
			WorldView& operator=(const WorldView&) = delete;

		private:
			float* view_;
			std::byte* frustum_;
			std::ptrdiff_t planeSize_;
			std::ptrdiff_t planeDistance_;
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

			const auto& layout = state.layout;
			int count = Get<int>(info, layout.infoLeafCount);
			auto* leaves = Get<const std::uint16_t*>(info, layout.infoLeaves);
			auto* fog = Get<const std::int16_t*>(info, layout.infoLeafFog);
			// from inside a stock map it's stock, the 3D skybox's view included: that one is always inside
			if (!moved && !outside)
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
			Put<int>(info, layout.infoLeafCount, static_cast<int>(newLeaves.size()));
			Put(info, layout.infoLeaves, newLeaves.data());
			Put(info, layout.infoLeafFog, newFog.data());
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
			auto* context = (*reinterpret_cast<GetRenderContextFn**>(materials))[state.layout.getRenderContextSlot](materials);
			if (context)
			{
				using AddRefFn = int (*)(void* self);
				(*reinterpret_cast<AddRefFn**>(context))[state.layout.addRefSlot](context);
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
			reinterpret_cast<ModeFn>(vtable[state.layout.matrixModeSlot])(context, MaterialModel);
			reinterpret_cast<MatrixFn>(vtable[state.layout.pushMatrixSlot])(context);
			reinterpret_cast<TranslateFn>(vtable[state.layout.translateSlot])(context, offset.x, offset.y, offset.z);
			worldShift = offset;
			state.drawWorldLists(self, list, flags, waterZAdjust, extra);
			worldShift.reset();
			reinterpret_cast<ModeFn>(vtable[state.layout.matrixModeSlot])(context, MaterialModel);
			reinterpret_cast<MatrixFn>(vtable[state.layout.popMatrixSlot])(context);
			using ReleaseFn = int (*)(void* self);
			reinterpret_cast<ReleaseFn>(vtable[state.layout.releaseSlot])(context);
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
			reinterpret_cast<ModeFn>(vtable[state.layout.matrixModeSlot])(context, MaterialModel);
			reinterpret_cast<MatrixFn>(vtable[state.layout.pushMatrixSlot])(context);
			reinterpret_cast<TranslateFn>(vtable[state.layout.translateSlot])(context, -worldShift->x, -worldShift->y, -worldShift->z);
			state.drawSkyBox(zFar, faces);
			reinterpret_cast<ModeFn>(vtable[state.layout.matrixModeSlot])(context, MaterialModel);
			reinterpret_cast<MatrixFn>(vtable[state.layout.popMatrixSlot])(context);
			using ReleaseFn = int (*)(void* self);
			reinterpret_cast<ReleaseFn>(vtable[state.layout.releaseSlot])(context);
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
			const auto& layout = state.layout;
			ViewWater water;
			if (Get<int>(out, layout.fogInfoVolume) != -1 || !state.water.seen || !state.water.seen(DoubleAt(eye), water))
				return;
			Put<int>(out, layout.fogInfoVolume, ClientWaterBase + water.id);
			Put<int>(out, layout.fogInfoLeaf, OpenLeaf());
			Put<bool>(out, layout.fogInfoEyeIn, water.eyeIn);
			Put<float>(out, layout.fogInfoDistance, water.distance);
			Put<float>(out, layout.fogInfoHeight, water.height);
			Put<void*>(out, layout.fogInfoMaterial, water.material);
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

		/// The partition's Init, which the partition patch hooks
		void PartitionInitHook(const float* worldMin, const float* worldMax)
		{
			auto& state = Current();
			SetMapBounds({DoubleAt(worldMin), DoubleAt(worldMax)});
			state.openLeaf = -1;
			state.searched = false;
		}
	}

	std::expected<ClientViewSites, std::string> ClientViewSites::Locate(const ModuleImage& image)
	{
		ClientViewSites found;
		auto atPoint = sites::EnumerateLeavesAtPoint.Resolve(image);
		if (!atPoint)
			return std::unexpected(atPoint.error());
		auto pointLeaf = atPoint->Capture<std::uintptr_t>("pointLeaf");
		if (!pointLeaf)
			return std::unexpected(pointLeaf.error());
		found.pointLeaf = *pointLeaf;

		for (auto [site, out] : {
				 std::pair{&sites::EnumerateLeavesInBox, &found.leavesInBox},
				 std::pair{&sites::EnumerateLeavesInSphere, &found.leavesInSphere},
				 std::pair{&sites::EnumerateLeavesAlongRay, &found.leavesAlongRay},
			 })
		{
			auto function = site->Resolve(image);
			if (!function)
				return std::unexpected(function.error());
			*out = function->Address();
		}

		auto build = sites::BuildWorldLists.Resolve(image);
		auto draw = sites::DrawWorldLists.Resolve(image);
		if (!build)
			return std::unexpected(build.error());
		if (!draw)
			return std::unexpected(draw.error());
		found.buildWorldLists = build->Address();
		found.drawWorldLists = draw->Address();

		auto visSetup = sites::VisSetup.Resolve(image);
		if (!visSetup)
			return std::unexpected(visSetup.error());
		auto visLeaf = sites::VisSetupLeaf.ResolveIn({reinterpret_cast<const std::byte*>(visSetup->Address()), VisSetupReach});
		auto visPointLeaf = visLeaf ? visLeaf->Capture<std::uintptr_t>("pointLeaf") : std::unexpected(visLeaf.error());
		if (!visPointLeaf || *visPointLeaf != found.pointLeaf)
			return std::unexpected("Map_VisSetup doesn't look up its origins' leaves as expected");
		found.visSetup = visSetup->Address();

		auto fogForward = sites::GetVisibleFogVolume.Resolve(image);
		if (!fogForward)
			return std::unexpected(fogForward.error());
		auto fogVolume = fogForward->Capture<std::uintptr_t>("fogVolume");
		if (!fogVolume)
			return std::unexpected(fogVolume.error());
		found.fogVolume = *fogVolume;
		auto fogState = sites::SetFogVolumeState.Resolve(image);
		if (!fogState)
			return std::unexpected(fogState.error());
		auto setFogVolumeState = fogState->Capture<std::uintptr_t>("setFogVolumeState");
		if (!setFogVolumeState)
			return std::unexpected(setFogVolumeState.error());
		found.setFogVolumeState = *setFogVolumeState;
		auto boxInWater = sites::BoxInWater.Resolve(image);
		if (!boxInWater)
			return std::unexpected(boxInWater.error());
		found.boxInWater = boxInWater->Address();

		auto skybox = sites::SkyboxVisible.Resolve(image);
		if (!skybox)
			return std::unexpected(skybox.error());
		found.skyboxVisible = skybox->Address();

		auto partition = PartitionBinary::Find(image);
		if (!partition)
			return std::unexpected(partition.error());
		found.partitionInit = partition->init;

		auto traces = TraceSites::Locate(image);
		if (!traces)
			return std::unexpected(traces.error());
		found.pointContents = traces->pointContents;

		auto sky = sites::SkyVisible.Resolve(image);
		if (!sky)
			return std::unexpected(sky.error());
		auto skyVisible = sky->Capture<std::ptrdiff_t>("skyVisible");
		if (!skyVisible)
			return std::unexpected(skyVisible.error());
		found.skyVisible = *skyVisible;

		auto drawSkyCall = sites::DrawSkyBoxCall.Get();
		if (!drawSkyCall)
			return std::unexpected(drawSkyCall.error());
		auto drawSkyPattern = Signature::Parse(*drawSkyCall);
		if (!drawSkyPattern)
			return std::unexpected(drawSkyPattern.error());
		auto skyCode = sky->Match();
		auto skyAt = skyCode - reinterpret_cast<std::uintptr_t>(image.code.data());
		auto skyReach = std::min(DrawSkyBoxReach, image.code.size() - skyAt);
		for (auto at : drawSkyPattern->FindAll({image.code.data() + skyAt, skyReach}))
		{
			auto target = CallTarget(skyCode + at + drawSkyPattern->Size() - 1);
			if (!target || (found.drawSkyBox && *target != found.drawSkyBox))
				return std::unexpected("R_DrawWorldLists doesn't draw the sky as expected");
			found.drawSkyBox = *target;
		}
		if (!found.drawSkyBox)
			return std::unexpected("R_DrawWorldLists' R_DrawSkyBox not found");

		auto frustum = sites::Frustum.Resolve(image);
		if (!frustum)
			return std::unexpected(frustum.error());
		auto frustumAddress = frustum->Capture<std::uintptr_t>("frustum");
		if (!frustumAddress)
			return std::unexpected(frustumAddress.error());
		found.frustum = *frustumAddress;
		return found;
	}

	std::expected<void, std::string> ClientViewPatch::Apply(const ModuleImage& image)
	{
		auto sites = ClientViewSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto layout = ResolveLayout();
		if (!layout)
			return std::unexpected(layout.error());
		auto& state = Current();
		state.layout = *layout;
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
		OnPartitionInit(&PartitionInitHook);
		return {};
	}
}
