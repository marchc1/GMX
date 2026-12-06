#pragma once

#include "gmx/level/bounce_probes.h"
#include "gmx/level/level.h"
#include "gmx/math/vector.h"
#include "gmx/world/lamps.h"
#include "gmx/world/model_lighting.h"
#include "gmx/world/sky_light.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

// A GMX map's light, worked out when it loads, by rasterizing and never by tracing rays: what the sun can see is a depth
// map of the world drawn from the sun around each part of the map that's lit, with what casts into it (the tiles'
// opaque meshes, the heightfield and the instances' shapes). A point is in sunlight where it isn't behind that depth,
// softened over the texels around it. The sky lights a surface by how much of the sky it faces and sees: a depth map
// toward each of a few dozen directions over the sky, with what's near, finer around meshes. A surface's point is
// compared from just off the surface along its normal, and a luxel on a face's edge from half a luxel inside it, so
// light doesn't reach through thin roofs and walls. A lamp lights as vrad's falloff has it, shadowed
// by a cube of six depth maps drawn from it with what's within its reach.
// The heightfield has a light texture per column, a texel every GroundTexel units with one on each edge, so a column's
// edge texels are where its neighbours' are. A column under a sea has a texel per height sample instead, and no
// shadows. The tiles' meshes have a texel per luxel of their charts (gmxmap.h)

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
		/// The part of texels that bounces, where some of the light has a light style. Empty when all of it bounces
		std::vector<math::Vector3f> bouncing;
	};

	/// Whether a mesh is drawn opaque and isn't an overlay: it casts shadows and bounces light
	bool BlocksLight(const Level& level, const gmxmap::Mesh& mesh);

	/// Whether a column is all under a sea, deeper than depth
	bool Submerged(const Level& level, const Column& column, double depth);

	struct LevelLight
	{
		/// By column, rows south to north, a texel on each edge: (tileSize / GroundTexel + 1) texels a side, or
		/// samplesPerColumn under a sea
		std::vector<LightTexture> columns;
		/// By MESHES record, its chart's size. Empty for a mesh without a chart
		std::vector<LightTexture> meshes;
		/// The bounced light models take around the meshes
		BounceProbes probes;
	};

	/// What an instance's model casts, as triangles in its own coordinates, three points each. Null for nothing
	using CasterShapeFn = std::function<const std::vector<math::Vector3f>*(std::uint32_t model)>;

	/// The sun, the sky and the lamps (world::LampsOf) on the map's columns and charts, and their light bounced between
	/// them (level_bounce.h)
	LevelLight LightLevel(const Level& level, const world::SkyLight& sky, std::span<const world::Lamp> lamps, const CasterShapeFn& shapes,
		int threads);

	/// What the lit ground reflects into a model's cube from below, near enough for any ground
	inline constexpr double GroundReflectivity = 0.25;

	/// A model's ambient cube from the share of the sky it sees toward +x, -x, +y, -y and up, and how much of the sun.
	/// The ground's reflection below takes the sky above and the sun
	world::LightCube AmbientCubeOf(const world::SkyLight& sky, const std::array<double, 5>& skyVisible, double sunVisible);

	/// The ambient light around each point as a model takes it: each face of the cube gets the sky that way the point
	/// sees, and the one below the ground's reflection, darker where the point is out of the sun. As the open ground's
	/// cube (world::OpenGroundAmbient) where nothing's near
	std::vector<world::LightCube> AmbientCubes(const Level& level, const world::SkyLight& sky, const CasterShapeFn& shapes,
		std::span<const math::Vector3d> points, int threads);

	/// The light of a surface that sees the sun and the sky as much as visible, as a texel holds it. Sky visibility is the
	/// share of the sky the surface faces that it sees
	math::Vector3f SurfaceLight(const world::SkyLight& sky, const math::Vector3d& normal, double sunVisible, double skyVisible = 1.0);
}
