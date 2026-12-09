#pragma once

#include "gmx/world/triangle_mesh.h"

// Fewer triangles for a mesh seen from far away: quadric error simplification (meshoptimizer's). The surface moves at most
// the error asked for, where materials or texture coordinates meet stays closed, and a texture slides at most that far.
// For the map tools' LOD, not the game

namespace gmx::world
{
	struct Simplified
	{
		TriangleMesh mesh;
		/// By vertex, the mesh's vertex it is
		std::vector<std::uint32_t> sources;
		/// How far its surface is from the mesh's at most, in world units
		double error = 0.0;
	};

	/// The mesh with as many triangles gone as can go while it stays within error of the surface. Vertices on a line x or
	/// y = a multiple of grid don't move, so meshes cut on that grid still meet. Parts smaller than error go
	Simplified Simplify(const TriangleMesh& mesh, double error, double grid);
}
