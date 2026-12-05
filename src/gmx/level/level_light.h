#pragma once

#include "gmx/level/level.h"
#include "gmx/math/vector.h"
#include "gmx/world/sky_light.h"

#include <cstdint>
#include <functional>
#include <vector>

// A GMX map's light, worked out when it loads, by rasterizing and never by tracing rays: what the sun can see is a depth
// map of the world drawn from the sun around each part of the map that's lit, with what casts into it (the tiles'
// opaque meshes, the heightfield and the instances' shapes). A point is in sunlight where it isn't behind that depth,
// softened over the texels around it. The sky lights a surface by how much of the sky it faces.
// The heightfield has a light texture per column, a texel every GroundTexel units with one on each edge, so a column's
// edge texels are where its neighbours' are. The tiles' meshes have a texel per luxel of their charts (gmxmap.h)

namespace gmx::level
{
	/// World units between the ground's light texels
	inline constexpr double GroundTexel = 64.0;

	/// Linear light
	struct LightTexture
	{
		int width = 0;
		int height = 0;
		std::vector<math::Vector3f> texels;
	};

	struct LevelLight
	{
		/// By column, (tileSize / GroundTexel + 1) texels a side, rows south to north
		std::vector<LightTexture> columns;
		/// By MESHES record, its chart's size. Empty for a mesh without a chart
		std::vector<LightTexture> meshes;
	};

	/// What an instance's model casts, as triangles in its own coordinates, three points each. Null for nothing
	using CasterShapeFn = std::function<const std::vector<math::Vector3f>*(std::uint32_t model)>;

	LevelLight LightLevel(const Level& level, const world::SkyLight& sky, const CasterShapeFn& shapes, int threads);

	/// The light of a surface that sees all of the sky, and the sun as much as visible, as a texel holds it
	math::Vector3f SurfaceLight(const world::SkyLight& sky, const math::Vector3d& normal, double sunVisible);
}
