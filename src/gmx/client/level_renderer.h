#pragma once

#include "gmx/level/bounce_probes.h"
#include "gmx/math/vector.h"
#include "gmx/world/model_lighting.h"
#include "gmx/world/sky_light.h"

#include <expected>
#include <memory>
#include <optional>
#include <string>

// The world of a GMX map (level/level.h) drawn by GMX after the map's own world lists: each tile's meshes as static meshes
// at their corners, with their materials' GMX_World copies (client/world_shader.h), and the instances as static props
// (client/static_props.h). The heightfield is a quadtree over its columns: the nearer a node, the more it gives way to
// its children, each read from every 2^level-th sample. Node meshes are made as they're needed, a few a frame, and the
// least recently drawn let go past a budget. A sea is a water quad over each drawn node that dips under it, facing up or
// down by which side the eye is on, drawn in the view's water surface pass. Tiles and nodes outside the view's frustum
// are skipped.
// Light is the map's light_environment's, worked out when the map loads (level/level_light.h): the columns' light
// textures and the meshes' charts, packed into lightmap pages. A mesh without a chart is lit as if nothing were in the
// way, from a page of a luxel per surface direction. Instances are lit by the sun, by an ambient cube from just over
// each one's top (level::AmbientCubes) with the light bounced there (level::BounceProbes), and by the lamps that reach
// them, chosen as the engine chooses a model's lights

namespace gmx::client
{
	std::expected<void, std::string> InstallLevelRenderer();

	/// Main thread, once a frame: makes the current map's graphics when it changes
	void UpdateLevelRenderer();

	/// HDRType_t: 0 none, 1 integer, 2 float. Main thread
	int CurrentHdrType();

	/// The current GMX map's sun and sky, as its light was worked out with. Nothing without one. Main thread
	std::optional<world::SkyLight> LevelSky();

	/// The current GMX map's lamps as the engine would load them from vrad's world lights, origins in the world. Main thread
	std::vector<world::ModelLight> LevelWorldLights();

	/// The current GMX map's light bounced onto models, as its light was worked out. Null without one. Main thread
	std::shared_ptr<const level::BounceProbes> LevelBounce();

	/// The GMX map's seas as the view's water (client/sea_water.h), from this id up
	inline constexpr int SeaWaterIds = 1 << 20;

	/// A sea as a view sees it
	struct SeenWater
	{
		/// Which, as SeaById takes it
		int id = -1;
		bool eyeIn = false;
		/// From the eye to its surface
		double distance = 0.0;
		/// Its surface's height, in the frame
		double height = 0.0;
		/// Its surface's material
		std::string material;
	};

	/// The sea an eye in the frame is in, else the nearest. Main thread
	std::optional<SeenWater> SeaSeenFrom(const math::Vector3d& eye);
	std::optional<SeenWater> SeaById(int id);
	/// Whether a box in the frame reaches into that sea, under its surface. Main thread
	bool BoxInSea(int id, const math::Vector3d& mins, const math::Vector3d& maxs);
}
