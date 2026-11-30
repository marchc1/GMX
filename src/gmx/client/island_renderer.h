#pragma once

#include "gmx/math/vector.h"

#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace gmx::world
{
	class ModelLighting;
	struct SkyLight;
	struct SkyKeys;
}

// Loaded islands drawn by GMX, after the map's own world lists. Each island map's faces become static meshes, one per
// material and lightmap page, with lightmap pages GMX makes from the map's baked lighting through the material system
// (bound as the user lightmap). Every placement draws them at its origin. A map's meshes are made the first time one of
// its islands is drawn, near or far, and kept while any of them is. Its pakfile is mounted for its materials.
// Generated content is drawn the same way: the faces of loaded chunks' brushes, a mesh per near cell of chunks, and past
// them coarse far cells out to the world's far range, generated at a lower detail with the loaded chunks cut out.
// Islands in far cells are drawn from far away: their opaque faces merged into a few meshes, coloured per vertex with
// each texture's average colour in the baked light.
// Placements and batches outside the view's frustum are skipped. No vis. Opaque placements are drawn nearest first, the
// translucent faces after them, the farthest placement first.
// Each island map is lit again under the world's sky on worker threads (world/relight.h), a coarse pass then a fine
// one, and its pages and its models' ambient light are swapped in as each pass lands. Until then it shows its own
// bake. -gmx_light_threads N sets the threads, 2 by default.
// Islands placed while the map runs (engine/chunk_streaming.h) are drawn as the world's own are, and a preview of one
// can be drawn see-through.
// Not drawn yet: island water, decals and overlays.
// -gmx_island_stats logs per frame averages every few seconds (draws, binds, cities in view, time drawing and
// updating). -gmx_no_island_draw loads islands without drawing them

namespace gmx::client
{
	std::expected<void, std::string> InstallIslandRenderer();

	/// Main thread, after the chunks update. viewer is the local player, in the world
	void UpdateIslandRenderer(const math::Vector3d& viewer);

	/// What lights models on a map's islands, read with its graphics. Null until they're loaded. Main thread
	std::shared_ptr<const world::ModelLighting> IslandModelLighting(std::string_view map);

	/// The current world's sun and sky, HDR or not as drawn: gmx.sky's when set. Main thread
	std::optional<world::SkyLight> WorldSky();

	/// A sun and sky over the world's own (gmx.sky), until the map changes: islands and the ground are lit again by
	/// it, and models. Nullopt goes back to the map's. Main thread
	void SetSkyOverride(std::optional<world::SkyKeys> keys);
	/// The sun and sky in effect as light_environment keys. Main thread
	std::optional<world::SkyKeys> CurrentSkyKeys();
	bool SkyOverridden();

	/// A map drawn see-through where an island of it would go, as it looks from far away
	struct IslandPreview
	{
		std::string map;
		math::Vector3d origin;
		int quarterTurns = 0;
	};

	/// Nullopt hides it. Main thread
	void SetIslandPreview(std::optional<IslandPreview> preview);
}
