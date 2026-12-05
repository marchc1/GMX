#pragma once

// A GMX map's world (level/level.h) in this process's physics environment, made once when the map's environment is: its
// pieces as convex hulls, one static object per tile, contents and surface, and its heightfield as a triangle soup per
// column. Each object is made at its tile's corner, so its shapes are small floats.
// Instances have no collision here, and seas no fluid

namespace gmx::vphysics
{
	/// Main thread, once a frame
	void UpdateLevelPhysics();
}
