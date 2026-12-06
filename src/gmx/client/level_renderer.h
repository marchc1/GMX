#pragma once

#include "gmx/world/sky_light.h"

#include <expected>
#include <optional>
#include <string>

// The world of a GMX map (level/level.h) drawn by GMX after the map's own world lists: each tile's meshes as static meshes
// at their corners, with their materials' GMX_World copies (client/world_shader.h), and the instances as static props
// (client/static_props.h). The heightfield is a quadtree over its columns: the nearer a node, the more it gives way to
// its children, each read from every 2^level-th sample. Node meshes are made as they're needed, a few a frame, and the
// least recently drawn let go past a budget. Tiles and nodes outside the view's frustum are skipped.
// Light is the map's light_environment's, worked out when the map loads (level/level_light.h): the columns' light
// textures and the meshes' charts, packed into lightmap pages. A mesh without a chart is lit as if nothing were in the
// way, from a page of a luxel per surface direction. Instances are lit by the sun and by an ambient cube from just over
// each one's top (level::AmbientCubes)

namespace gmx::client
{
	std::expected<void, std::string> InstallLevelRenderer();

	/// Main thread, once a frame: makes the current map's graphics when it changes
	void UpdateLevelRenderer();

	/// The current GMX map's sun and sky, as its light was worked out with. Nothing without one. Main thread
	std::optional<world::SkyLight> LevelSky();
}
