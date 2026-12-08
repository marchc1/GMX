#pragma once

#include "gmx/math/vector.h"
#include "gmx/partition/spatial_grid.h"

#include <functional>

// Decals and shadows on a GMX map's own surfaces (client/world_effects_patch.h), as the engine puts them on a BSP's.
// A decal is cut from the surfaces around where it's shot, projected along the front of the nearest one, and lit by
// their lightmaps. A shadow is cut from those facing it in its volume, with its texture and fade where the engine's
// ShadowInfo_t has them. Both are drawn after the map's opaque surfaces, with the engine's materials.
// There are DecalLimit decals at most, the oldest let go first. r_cleardecals and a new map let them all go

namespace gmx::client
{
	inline constexpr std::size_t DecalLimit = 2048;

	/// In a view of the map, after its opaque surfaces. visible: whether a box in the world is in the view. Main thread
	void DrawWorldOverlays(void* context, const math::Vector3d& frame, const std::function<bool(const partition::Bounds&)>& visible);
}
