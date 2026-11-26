#include "gmx/engine/pvs_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/engine/partition_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"
#include "gmx/platform/rtti.h"

#include <cstring>
#include <format>
#include <optional>
#include <vector>

namespace gmx::engine
{
	namespace
	{
		struct Slot
		{
			int index;
			const char* pattern;
			const char* name;
		};

		// CVEngineServer's vtable
		constexpr Slot ClusterForOrigin{11, "48 83 EC 28 48 8B CA E8 ?? ?? ?? ?? 8B C8 48 83 C4 28 E9", "GetClusterForOrigin"};
		constexpr Slot PvsForCluster{12, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 49 8B F1 41 8B F8 8B EA E8",
			"GetPVSForCluster"};
		constexpr Slot OriginInPvs{13, "48 89 5C 24 08 57 48 83 EC 20 48 8B CA 41 8B D9 49 8B F8 E8", "CheckOriginInPVS"};
		constexpr Slot BoxInPvs{14, "48 83 EC 28 49 8B C1 4D 8B D0 44 8B 4C 24 50 48 8B CA 4C 8B C0 49 8B D2 E8", "CheckBoxInPVS"};

		// Message_DetermineMulticastRecipients: straight on to SV_DetermineMulticastRecipients(usepas, origin, players)
		constexpr Slot MulticastRecipients{41, "49 8B C0 0F B6 CA 48 8B D0 4D 8B C1 E9", "Message_DetermineMulticastRecipients"};
		constexpr std::size_t MulticastJump = 12;
		/// CBitVec<ABSOLUTE_PLAYER_LIMIT>
		constexpr std::size_t PlayerWords = 8;

		constexpr int OutsideCluster = 0;

		using ClusterForOriginFn = int (*)(void* self, const float* origin);
		using PvsForClusterFn = int (*)(void* self, int cluster, int length, unsigned char* pvs);
		using OriginInPvsFn = bool (*)(void* self, const float* origin, const unsigned char* pvs, int size);
		using BoxInPvsFn = bool (*)(void* self, const float* mins, const float* maxs, const unsigned char* pvs, int size);
		using RecipientsFn = void (*)(bool usePas, const float* origin, std::uint32_t* players);

		struct State
		{
			std::vector<Detour> detours;
			ClusterForOriginFn clusterForOrigin = nullptr;
			PvsForClusterFn pvsForCluster = nullptr;
			OriginInPvsFn originInPvs = nullptr;
			BoxInPvsFn boxInPvs = nullptr;
			RecipientsFn recipients = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		// the last cluster asked for was for a point outside the map
		thread_local bool askedOutside = false;

		/// In a query frame a point is relative to it
		math::Vector3d World(const float* point)
		{
			math::Vector3d world{point[0], point[1], point[2]};
			if (auto frame = FrameOrigin())
				world = *frame + world;
			return world;
		}

		bool Outside(const math::Vector3d& point)
		{
			auto map = MapBounds();
			if (!map)
				return false;
			for (int i = 0; i < 3; ++i)
			{
				if (point[i] < map->min[i] || point[i] > map->max[i])
					return true;
			}
			return false;
		}

		bool Outside(const float* point)
		{
			return Outside(World(point));
		}

		/// The engine's BSP lookups are world space. A point in the map, from a frame, goes to them as world
		template <class Call>
		auto WithWorld(const float* point, Call call)
		{
			if (!FrameOrigin())
				return call(point);
			auto world = mirror::Narrow(World(point));
			return call(&world.x);
		}

		/// Outside the map is open space, in the world (util.IsInWorld is a cluster that isn't -1). It gets the first
		/// cluster, whose PVS asked for next is everything
		int ClusterForOriginHook(void* self, const float* origin)
		{
			askedOutside = origin && Outside(origin);
			if (askedOutside)
				return OutsideCluster;
			if (!origin)
				return Current().clusterForOrigin(self, origin);
			return WithWorld(origin, [&](const float* point) { return Current().clusterForOrigin(self, point); });
		}

		int PvsForClusterHook(void* self, int cluster, int length, unsigned char* pvs)
		{
			int bytes = Current().pvsForCluster(self, cluster, length, pvs);
			if (cluster == OutsideCluster && askedOutside && pvs && bytes > 0 && bytes <= length)
				std::memset(pvs, 0xFF, static_cast<std::size_t>(bytes));
			askedOutside = false;
			return bytes;
		}

		bool OriginInPvsHook(void* self, const float* origin, const unsigned char* pvs, int size)
		{
			if (!origin)
				return Current().originInPvs(self, origin, pvs, size);
			if (Outside(origin))
				return true;
			return WithWorld(origin, [&](const float* point) { return Current().originInPvs(self, point, pvs, size); });
		}

		bool BoxInPvsHook(void* self, const float* mins, const float* maxs, const unsigned char* pvs, int size)
		{
			if (!mins || !maxs)
				return Current().boxInPvs(self, mins, maxs, pvs, size);
			if (Outside(mins) || Outside(maxs))
				return true;
			if (!FrameOrigin())
				return Current().boxInPvs(self, mins, maxs, pvs, size);
			auto low = mirror::Narrow(World(mins));
			auto high = mirror::Narrow(World(maxs));
			return Current().boxInPvs(self, &low.x, &high.x, pvs, size);
		}

		/// Who hears a sound or a temp entity played at origin: from outside the map, everyone
		void RecipientsHook(bool usePas, const float* origin, std::uint32_t* players)
		{
			auto& state = Current();
			if (!origin)
				return state.recipients(usePas, origin, players);
			WithWorld(origin, [&](const float* point) {
				state.recipients(usePas, point, players);
				return 0;
			});
			if (players && Outside(origin))
				std::memset(players, 0xFF, PlayerWords * sizeof(std::uint32_t));
		}

		std::expected<std::uintptr_t, std::string> SlotFunction(const std::uintptr_t* vtable, const Slot& slot)
		{
			auto function = vtable[slot.index];
			auto pattern = Signature::Parse(slot.pattern);
			if (!pattern || !pattern->MatchesStartOf({reinterpret_cast<const std::byte*>(function), 0x40}))
				return std::unexpected(std::format("CVEngineServer::{} doesn't look as expected", slot.name));
			return function;
		}
	}

	std::expected<PvsSites, std::string> PvsSites::Locate(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CVEngineServer");
		if (!vtable)
			return std::unexpected(vtable.error());
		PvsSites sites;
		for (auto [slot, out] : {std::pair{&ClusterForOrigin, &sites.clusterForOrigin}, std::pair{&PvsForCluster, &sites.pvsForCluster},
				 std::pair{&OriginInPvs, &sites.originInPvs}, std::pair{&BoxInPvs, &sites.boxInPvs}})
		{
			auto function = SlotFunction(*vtable, *slot);
			if (!function)
				return std::unexpected(function.error());
			*out = *function;
		}
		auto multicast = SlotFunction(*vtable, MulticastRecipients);
		if (!multicast)
			return std::unexpected(multicast.error());
		sites.recipients = RelativeTarget(*multicast + MulticastJump + 1);
		return sites;
	}

	std::expected<void, std::string> PvsPatch::Apply(const ModuleImage& image)
	{
		auto sites = PvsSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto& state = Current();
		auto hook = [&]<class Fn>(std::uintptr_t target, Fn replacement, Fn& original) -> std::expected<void, std::string> {
			auto detour = Detour::Create(reinterpret_cast<void*>(target), reinterpret_cast<void*>(replacement));
			if (!detour)
				return std::unexpected(detour.error());
			original = detour->Original<Fn>();
			if (auto enabled = detour->Enable(); !enabled)
				return enabled;
			state.detours.push_back(std::move(*detour));
			return {};
		};
		for (auto hooked : {
				 hook(sites->clusterForOrigin, &ClusterForOriginHook, state.clusterForOrigin),
				 hook(sites->pvsForCluster, &PvsForClusterHook, state.pvsForCluster),
				 hook(sites->originInPvs, &OriginInPvsHook, state.originInPvs),
				 hook(sites->boxInPvs, &BoxInPvsHook, state.boxInPvs),
				 hook(sites->recipients, &RecipientsHook, state.recipients),
			 })
		{
			if (!hooked)
				return hooked;
		}
		return {};
	}
}
