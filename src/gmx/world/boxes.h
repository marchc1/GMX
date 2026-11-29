#pragma once

#include "gmx/partition/spatial_grid.h"
#include "gmx/world/generator.h"

#include <optional>
#include <string>
#include <vector>

namespace gmx::world
{
	/// Sharing a face isn't overlapping
	bool OverlapsInside(const partition::Bounds& a, const partition::Bounds& b);

	std::optional<partition::Bounds> Intersection(const partition::Bounds& a, const partition::Bounds& b);

	/// What's left of box with hole cut out, as up to six boxes that don't overlap
	std::vector<partition::Bounds> Subtract(const partition::Bounds& box, const partition::Bounds& hole);

	/// Subtract for every hole
	std::vector<partition::Bounds> SubtractAll(std::vector<partition::Bounds> boxes, const std::vector<partition::Bounds>& holes);

	/// Six axial sides. The top gets top, the rest sides
	Brush BoxBrush(const partition::Bounds& box, const BrushSide& top, const std::string& sides);
}
