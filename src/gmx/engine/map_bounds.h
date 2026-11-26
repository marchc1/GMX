#pragma once

#include "gmx/partition/spatial_grid.h"

#include <optional>

namespace gmx::engine
{
	/// The world's bounds, as the engine gave them to the partition at map load
	std::optional<partition::Bounds> MapBounds();
	void SetMapBounds(const partition::Bounds& bounds);
	void ForgetMapBounds();

	/// Outside the map's bounds, where there's no world
	bool OutsideMap(const partition::Bounds& box);
}
