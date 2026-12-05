#include "gmx/engine/map_bounds.h"

#include "gmx/engine/map_files_patch.h"
#include "gmx/level/level.h"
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
		auto level = LastOpenedLevel();
		level::SetCurrentLevel(level);
		if (level)
			Log::Info("map {}: GMX map on", level->name);
	}

	void ForgetMapBounds()
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		state.map.reset();
		world::SetCurrentWorld(nullptr);
		level::SetCurrentLevel(nullptr);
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
		return OutsideMap({point, point}) || world::CurrentWorld() != nullptr || level::CurrentLevel() != nullptr;
	}
}
