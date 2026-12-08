#pragma once

#include "gmx/level/level.h"
#include "gmx/math/vector.h"
#include "gmx/partition/spatial_grid.h"

#include <span>
#include <utility>
#include <vector>

// A GMX map's own triangles cut to a convex volume, for what the engine draws over a BSP's surfaces instead: decals,
// shadows. The meshes' opaque triangles and the heightfield's cells, each cut by the volume's planes, keep where their
// light is on the lightmap pages

namespace gmx::level
{
	/// Where a surface's light block is on the lightmap pages, page -1 for none
	struct LightPlace
	{
		int page = -1;
		/// The block's corner on its page, in luxels
		double x = 0.0;
		double y = 0.0;
		/// A bumped block's map width, else 0
		int mapWidth = 0;
	};

	struct LightLayout
	{
		/// By MESHES record
		std::vector<LightPlace> meshes;
		/// By column. Its luxels are groundSpacing apart, from the column's corner
		std::vector<LightPlace> columns;
		double groundSpacing = 0.0;
		/// Width and height by page
		std::vector<std::pair<int, int>> pageSizes;
	};

	/// What's kept: normal . point + distance >= 0
	struct ClipPlane
	{
		math::Vector3d normal;
		double distance = 0.0;
	};

	struct PatchVertex
	{
		math::Vector3d position;
		/// On its page, 0 to 1, and a bumped block's map width over the page's
		float lightmap[2] = {};
		float lightmapOffset = 0.0f;
	};

	/// Triangles on one page, three vertices each, wound as the map's
	struct Patch
	{
		int page = -1;
		std::vector<PatchVertex> vertices;
		/// Their front's, a triangle each
		std::vector<math::Vector3f> normals;
	};

	/// The triangles reaching into box, those facing so that normal . facing >= minFacing, cut by the planes. Translucent
	/// meshes are left out
	std::vector<Patch> ClipSurfaces(const Level& level, const LightLayout& light, const partition::Bounds& box,
		std::span<const ClipPlane> planes, const math::Vector3d& facing, double minFacing);

	/// The front of the triangle nearest a point, within reach. Nullopt with none
	std::optional<math::Vector3d> NearestSurfaceNormal(const Level& level, const math::Vector3d& point, double reach);
}
