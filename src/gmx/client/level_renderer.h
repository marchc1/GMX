#pragma once

#include <expected>
#include <string>

// The world of a GMX map (level/level.h) drawn by GMX after the map's own world lists: each tile's meshes and each
// heightfield column as static meshes at their corners, with their materials' GMX_World copies (client/world_shader.h),
// and the instances as static props (client/static_props.h). Tiles and columns outside the view's frustum are skipped.
// Light is the map's light_environment: its sun and sky on each surface as if nothing were in the way, in a lightmap
// page of a luxel per surface direction for the tiles' meshes and a luxel per sample for the columns. Instances are lit
// by the sun and by the sky's ambient light over open ground

namespace gmx::client
{
	std::expected<void, std::string> InstallLevelRenderer();

	/// Main thread, once a frame: makes the current map's graphics when it changes
	void UpdateLevelRenderer();
}
