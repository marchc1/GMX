#include "gmx/world/boxes.h"

#include <algorithm>

namespace gmx::world
{
	bool OverlapsInside(const partition::Bounds& a, const partition::Bounds& b)
	{
		for (std::size_t axis = 0; axis < 3; ++axis)
		{
			if (a.min[axis] >= b.max[axis] || a.max[axis] <= b.min[axis])
				return false;
		}
		return true;
	}

	std::optional<partition::Bounds> Intersection(const partition::Bounds& a, const partition::Bounds& b)
	{
		if (!OverlapsInside(a, b))
			return std::nullopt;
		partition::Bounds both;
		for (std::size_t axis = 0; axis < 3; ++axis)
		{
			both.min[axis] = std::max(a.min[axis], b.min[axis]);
			both.max[axis] = std::min(a.max[axis], b.max[axis]);
		}
		return both;
	}

	std::vector<partition::Bounds> Subtract(const partition::Bounds& box, const partition::Bounds& hole)
	{
		auto cut = Intersection(box, hole);
		if (!cut)
			return {box};
		std::vector<partition::Bounds> left;
		// slabs below and above the cut along each axis, then narrow to the cut on that axis
		auto rest = box;
		for (std::size_t axis = 0; axis < 3; ++axis)
		{
			if (rest.min[axis] < cut->min[axis])
			{
				auto below = rest;
				below.max[axis] = cut->min[axis];
				left.push_back(below);
			}
			if (rest.max[axis] > cut->max[axis])
			{
				auto above = rest;
				above.min[axis] = cut->max[axis];
				left.push_back(above);
			}
			rest.min[axis] = cut->min[axis];
			rest.max[axis] = cut->max[axis];
		}
		return left;
	}

	std::vector<partition::Bounds> SubtractAll(std::vector<partition::Bounds> boxes, const std::vector<partition::Bounds>& holes)
	{
		for (const auto& hole : holes)
		{
			std::vector<partition::Bounds> next;
			for (const auto& box : boxes)
			{
				auto pieces = Subtract(box, hole);
				next.insert(next.end(), pieces.begin(), pieces.end());
			}
			boxes = std::move(next);
		}
		return boxes;
	}

	Brush BoxBrush(const partition::Bounds& box, const BrushSide& top, const std::string& sides)
	{
		Brush brush;
		auto side = [&](math::Vector3d normal, double distance) {
			BrushSide made;
			made.normal = normal;
			made.distance = distance;
			made.material = sides;
			brush.sides.push_back(made);
		};
		auto up = top;
		up.normal = {0.0, 0.0, 1.0};
		up.distance = box.max.z;
		brush.sides.push_back(up);
		side({0.0, 0.0, -1.0}, -box.min.z);
		side({1.0, 0.0, 0.0}, box.max.x);
		side({-1.0, 0.0, 0.0}, -box.min.x);
		side({0.0, 1.0, 0.0}, box.max.y);
		side({0.0, -1.0, 0.0}, -box.min.y);
		return brush;
	}
}
