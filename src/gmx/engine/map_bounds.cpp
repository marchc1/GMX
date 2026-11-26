#include "gmx/engine/map_bounds.h"

#include <mutex>

namespace gmx::engine
{
	namespace
	{
		struct State
		{
			std::mutex mutex;
			std::optional<partition::Bounds> map;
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
		std::scoped_lock lock(state.mutex);
		state.map = bounds;
	}

	void ForgetMapBounds()
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		state.map.reset();
	}

	bool OutsideMap(const partition::Bounds& box)
	{
		auto map = MapBounds();
		return map && !partition::Overlaps(box, *map);
	}
}
