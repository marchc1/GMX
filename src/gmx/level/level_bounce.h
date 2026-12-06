#pragma once

#include "gmx/level/level.h"
#include "gmx/level/level_light.h"

// Light bounced between a GMX map's surfaces, as vrad's radiosity bounces it, worked out when the map loads by
// rasterizing. The map is drawn as bundles of parallel lines in a few dozen directions over the whole sphere, keeping
// every surface each line passes through, in order along it. On a line a surface sees the next surface its front faces,
// and a line meets a surface more often the more squarely it faces the line, so the light falling on a surface is the
// mean of what it sees: the light on each surface seen times that surface's reflectivity, and nothing where its line
// leaves the map or meets the back of a face. Worked out BounceCount times over, that's light bounced that many times.
// The meshes' charts take part, and the ground's texels near them. Instances don't, as static props don't in vrad's
// bounce. Overlays get no bounced light.
// Models take it from points on a grid over the meshes (bounce_probes.h), each looking both ways along its line in every
// bundle

namespace gmx::level
{
	inline constexpr int BounceCount = 4;

	/// Adds bounced light to light's charts, and to its ground texels near them, and sets light's probes. light holds the
	/// direct light, and only the textures' bouncing part of it bounces where they have one
	void AddBouncedLight(const Level& level, LevelLight& light, int threads);
}
