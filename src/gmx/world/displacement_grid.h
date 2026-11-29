#pragma once

#include "gmx/math/vector.h"

#include <optional>
#include <vector>

namespace gmxbsp
{
	struct Map;
	struct Face;
}

// A displacement's surface the way CCoreDispInfo builds it (builddisp.cpp): a grid over its face's quad, starting at
// the corner nearest its start position, each vertex pushed out along its offset. Drawn and collided with the same
// triangles

namespace gmx::world
{
	struct DisplacementGrid
	{
		/// 2^power + 1 vertices a side
		int size = 0;
		/// Vertex i * size + j: i runs from the start corner to the next one in the face's winding, j to the one before it
		std::vector<math::Vector3d> flat;
		std::vector<math::Vector3d> positions;
		/// 0 to 255, how much of the blend's second texture shows
		std::vector<float> alphas;
		/// CCoreDispInfo's surface flags, from a minTess with its high bit set
		int flags = 0;
	};

	/// SURF_NOPHYSICS_COLL: CM_CreateDispPhysCollide (engine.dll 0x18018d600 in 2026.09.17) makes no physics for it
	inline constexpr int DisplacementNoPhysics = 0x2;

	/// A face's points in its edges' order
	std::vector<math::Vector3d> FacePoints(const gmxbsp::Map& map, const gmxbsp::Face& face);

	/// Null when the face isn't a displacement or its data is cut short
	std::optional<DisplacementGrid> DisplacementOf(const gmxbsp::Map& map, const gmxbsp::Face& face);

	/// CCoreDispInfo::CalcNormalFromEdges: the average normal of the triangles around vertex i * size + j. Not normalized
	math::Vector3d DisplacementNormal(const DisplacementGrid& grid, int i, int j);

	/// GenerateCollisionSurface's triangles as grid indices, three each. The diagonal flips with the index's parity
	std::vector<int> DisplacementTriangles(int size);
}
