#pragma once

#include "gmx/world/generator.h"

#include <span>
#include <utility>
#include <vector>

// A brush's drawn sides as polygons, the way vbsp makes faces: each side's plane cut down by the brush's other planes.
// Sides without a material or with a tools material (nodraw and the like) aren't drawn

namespace gmx::world
{
	struct BrushFace
	{
		/// Clockwise seen from outside, as the engine winds faces
		std::vector<math::Vector3d> points;
		math::Vector3d normal;
		const BrushSide* side = nullptr;
	};

	/// The faces point into the brushes, which have to outlive them
	std::vector<BrushFace> FacesOf(std::span<const Brush> brushes);

	/// One side of a convex solid given by its outward planes (normal, distance): the side's plane cut down by the
	/// others, clockwise seen from outside. Empty when nothing's left of it
	std::vector<math::Vector3d> SidePolygon(std::span<const std::pair<math::Vector3d, double>> planes, std::size_t side);

	/// What's left of a face outside a vertical column (box's x and y, any height), as convex pieces
	std::vector<BrushFace> OutsideColumn(const BrushFace& face, const partition::Bounds& box);
}
