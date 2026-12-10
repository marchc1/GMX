#include "gmx/engine/pvs_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/engine/map_bounds.h"
#include "gmx/engine/partition_patch.h"
#include "gmx/engine/pvs_sites.h"
#include "gmx/hooking/detour.h"
#include "gmx/mirror/mirror.h"

#include <cstring>
#include <format>
#include <optional>
#include <vector>

namespace gmx::engine
{
	namespace
	{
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
			std::size_t playerWords = 0;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		// the last cluster asked for was for a point outside the map
		thread_local bool askedOutside = false;

		/// In a query frame a point is relative to it. Only the server asks, so never the client's frame
		math::Vector3d World(const float* point)
		{
			math::Vector3d world{point[0], point[1], point[2]};
			if (auto frame = ThreadFrame())
				world = *frame + world;
			return world;
		}

		bool Outside(const math::Vector3d& point)
		{
			return InOpenSpace(point);
		}

		bool Outside(const float* point)
		{
			return Outside(World(point));
		}

		/// The engine's BSP lookups are world space. A point in the map, from a frame, goes to them as world, where the
		/// game's client view (client_view_patch.h) doesn't move it again
		template <class Call>
		auto WithWorld(const float* point, Call call)
		{
			auto world = mirror::Narrow(World(point));
			QueryFrame absolute({});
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
			auto low = mirror::Narrow(World(mins));
			auto high = mirror::Narrow(World(maxs));
			QueryFrame absolute({});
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
				std::memset(players, 0xFF, state.playerWords * sizeof(std::uint32_t));
		}
	}

	std::expected<PvsSites, std::string> PvsSites::Locate(const ModuleImage& image)
	{
		PvsSites found;
		for (auto [site, out] : {std::pair{&sites::ClusterForOrigin, &found.clusterForOrigin},
				 std::pair{&sites::PvsForCluster, &found.pvsForCluster}, std::pair{&sites::OriginInPvs, &found.originInPvs},
				 std::pair{&sites::BoxInPvs, &found.boxInPvs}})
		{
			auto function = site->Resolve(image);
			if (!function)
				return std::unexpected(function.error());
			*out = function->Address();
		}
		auto multicast = sites::MulticastRecipients.Resolve(image);
		if (!multicast)
			return std::unexpected(multicast.error());
		auto recipients = multicast->Capture<std::uintptr_t>("recipients");
		if (!recipients)
			return std::unexpected(recipients.error());
		found.recipients = *recipients;
		return found;
	}

	std::expected<void, std::string> PvsPatch::Apply(const ModuleImage& image)
	{
		auto found = PvsSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto playerWords = sites::PlayerWords.Get();
		if (!playerWords)
			return std::unexpected(playerWords.error());
		auto& state = Current();
		state.playerWords = *playerWords;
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
				 hook(found->clusterForOrigin, &ClusterForOriginHook, state.clusterForOrigin),
				 hook(found->pvsForCluster, &PvsForClusterHook, state.pvsForCluster),
				 hook(found->originInPvs, &OriginInPvsHook, state.originInPvs),
				 hook(found->boxInPvs, &BoxInPvsHook, state.boxInPvs),
				 hook(found->recipients, &RecipientsHook, state.recipients),
			 })
		{
			if (!hooked)
				return hooked;
		}
		return {};
	}
}
