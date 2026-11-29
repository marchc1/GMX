#pragma once

#include <expected>
#include <string>

// Loaded islands drawn by GMX, after the map's own world lists. Each island map's faces become static meshes, one per
// material and lightmap page, with lightmap pages GMX makes from the map's baked lighting through the material system
// (bound as the user lightmap). Every placement draws them at its origin. A map's meshes are made the first time one of
// its islands loads near this client and kept while any of them is loaded. Its pakfile is mounted for its materials.
// Placements and batches outside the view's frustum are skipped. No vis. Translucent faces come after the opaque ones,
// the farthest placement first.
// Not drawn yet: displacements, water, decals and overlays.
// -gmx_island_stats logs per frame averages every few seconds (draws, binds, cities in view, time drawing and
// updating). -gmx_no_island_draw loads islands without drawing them

namespace gmx::client
{
	std::expected<void, std::string> InstallIslandRenderer();

	/// Main thread, after the chunks update
	void UpdateIslandRenderer();
}
