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

		// DRAWWORLDLISTS_DRAW_SKYBOX, and R_DrawWorldLists drawing the sky with it only if the list saw sky
		constexpr unsigned long DrawSkybox = 0x10;
		constexpr const char* SkyVisiblePattern = "41 F6 C6 10 0F 84 ?? ?? ?? ?? 41 80 BC 24 ?? ?? ?? ?? 00";
		constexpr std::size_t SkyVisibleDisplacement = 14;

		using PointLeafFn = int (*)(const float* point);
		using LeavesInBoxFn = bool (*)(void* self, const float* mins, const float* maxs, void* enumerator, std::intptr_t context);
		using LeavesInSphereFn = bool (*)(void* self, const float* center, float radius, void* enumerator, std::intptr_t context);
		using LeavesAlongRayFn = bool (*)(void* self, const std::byte* ray, void* enumerator, std::intptr_t context);
		using BuildWorldListsFn = void (*)(void* self, void* list, std::byte* info, int forceViewLeaf, const void* visData,
			bool shadowDepth, float* waterHeight);
		using DrawWorldListsFn = void (*)(void* self, void* list, unsigned long flags, float waterZAdjust, std::uintptr_t extra);
		using SkyboxVisibleFn = int (*)(void* self, const float* point);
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
			InitFn init = nullptr;
			PointContentsFn pointContents = nullptr;
			/// CWorldRenderList: whether sky is in view
			std::ptrdiff_t skyVisible = 0;
			/// The open leaf, -1 until found for this map
			std::atomic<int> openLeaf = -1;
			std::atomic<bool> searched = false;
			std::mutex mutex;
			std::unordered_map<const std::byte*, LeafList> lists;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		math::Vector3d DoubleAt(const float* v)
		{
			return {v[0], v[1], v[2]};
		}

		bool IsZero(const math::Vector3d& v)
		{
			return v.x == 0.0 && v.y == 0.0 && v.z == 0.0;
		}

		/// Outside the map, or in a GMX world outside its island: where the island's sky walls were is open too
		bool InOpenSpace(const math::Vector3d& point)
		{
			if (OutsideMap({point, point}))
				return true;
			auto world = world::CurrentWorld();
			return world && !partition::Contains(world->interior, point);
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

		/// An empty leaf low in the map with sky over it, else any empty one. Points go to the BSP as world here
		int FindOpenLeaf()
		{
			auto& state = Current();
			auto map = MapBounds();
			if (!map)
				return -1;
			QueryFrame world(math::Vector3d{});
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
			if (InOpenSpace(world))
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

		void BuildWorldListsHook(void* self, void* list, std::byte* info, int forceViewLeaf, const void* visData, bool shadowDepth,
			float* waterHeight)
		{
			auto& state = Current();
			state.buildWorldLists(self, list, info, forceViewLeaf, visData, shadowDepth, waterHeight);
			auto frame = ClientFrame();
			if (!frame || !info)
				return;
			int open = OpenLeaf();
			if (open < 0)
				return;

			int count = Get<int>(info, InfoLeafCount);
			auto* leaves = Get<const std::uint16_t*>(info, InfoLeaves);
			auto* fog = Get<const std::int16_t*>(info, InfoLeafFog);
			bool far = !IsZero(*frame);
			if (!far)
			{
				// from inside the map it's stock, the 3D skybox's view included: that one is always inside
				using ViewOriginFn = const float* (*)(void* self);
				auto view = DoubleAt((*reinterpret_cast<ViewOriginFn**>(self))[ViewOriginSlot](self));
				if (!InOpenSpace(view))
					return;
				if (std::find(leaves, leaves + count, static_cast<std::uint16_t>(open)) != leaves + count)
					return;
			}

			std::scoped_lock lock(state.mutex);
			auto& buffers = state.lists[info];
			auto& newLeaves = buffers.leaves;
			auto& newFog = buffers.fog;
			newLeaves.clear();
			newFog.clear();
			if (!far)
			{
				newLeaves.assign(leaves, leaves + count);
				newFog.assign(fog, fog + count);
			}
			newLeaves.push_back(static_cast<std::uint16_t>(open));
			newFog.push_back(-1);
			Put<int>(info, InfoLeafCount, static_cast<int>(newLeaves.size()));
			Put(info, InfoLeaves, newLeaves.data());
			Put(info, InfoLeafFog, newFog.data());
		}

		void DrawWorldListsHook(void* self, void* list, unsigned long flags, float waterZAdjust, std::uintptr_t extra)
		{
			auto& state = Current();
			auto frame = ClientFrame();
			bool far = frame && !IsZero(*frame);
			if (far)
				flags &= DrawSkybox;
			// it's the map's surfaces that say whether sky is in view, and there are none out here
			bool open = far;
			if (frame && !far)
			{
				using ViewOriginFn = const float* (*)(void* self);
				open = InOpenSpace(DoubleAt((*reinterpret_cast<ViewOriginFn**>(self))[ViewOriginSlot](self)));
			}
			if (open && list && state.skyVisible)
				*(static_cast<std::byte*>(list) + state.skyVisible) = std::byte{1};
			state.drawWorldLists(self, list, flags, waterZAdjust, extra);
		}

		int SkyboxVisibleHook(void* self, const float* point)
		{
			auto& state = Current();
			auto frame = ClientFrame();
			// the map's leaves out there are solid and see no sky
			if (frame && InOpenSpace(DoubleAt(point) + *frame))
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
		return sites;
	}

	std::expected<void, std::string> ClientViewPatch::Apply(const ModuleImage& image)
	{
		auto sites = ClientViewSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto& state = Current();
		state.skyVisible = sites->skyVisible;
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
