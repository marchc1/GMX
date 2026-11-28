#include "gmx/engine/map_bounds.h"

#include "gmx/engine/map_files_patch.h"
#include "gmx/log.h"
#include "gmx/world/world.h"

#include <atomic>
#include <mutex>

namespace gmx::engine
{
	namespace
	{
		struct State
		{
			std::mutex mutex;
			std::optional<partition::Bounds> map;
			std::atomic<std::uint64_t> loads = 0;
		};

		State& Current()
		{
			static State state;
			return state;
		}
	}

	std::optional<partition::Bounds> MapBounds()
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		return state.map;
	}

	void SetMapBounds(const partition::Bounds& bounds)
	{
		auto& state = Current();
		{
			std::scoped_lock lock(state.mutex);
			state.map = bounds;
		}
		++state.loads;
		auto world = LastOpenedWorld();
		world::SetCurrentWorld(world);
		if (world)
			Log::Info("map {}: GMX world on", world->map);
	}

	void ForgetMapBounds()
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		state.map.reset();
		world::SetCurrentWorld(nullptr);
	}

	std::uint64_t MapLoads()
	{
		return Current().loads.load();
	}

	bool OutsideMap(const partition::Bounds& box)
	{
		auto map = MapBounds();
		return map && !partition::Overlaps(box, *map);
	}

	bool InOpenSpace(const math::Vector3d& point)
	{
		if (OutsideMap({point, point}))
			return true;
		auto world = world::CurrentWorld();
		return world && !partition::Contains(world->interior, point);
	}
}
