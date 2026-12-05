#pragma once

#include "gmx/math/vector.h"

#include <cstdint>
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

// Loaded BSP-inserts drawn by GMX, after the map's own world lists. Each BSP-insert map's faces become static meshes, one per
// material and lightmap page, with lightmap pages GMX makes from the map's baked lighting through the material system
// (bound as the user lightmap). Every placement draws them at its origin. A map's meshes are made the first time one of
// its BSP-inserts is drawn, near or far, and kept while any of them is: read and meshed on a worker thread, then made a
// few maps a frame. Until then far cells aren't cut for it. Its pakfile is mounted for its materials.
// A loaded chunk's generated content is a BSP-insert of its own, drawn the same way. Past the loaded chunks, far cells
// out to the world's far range are generated at lower details, coarser further out, with the loaded chunks cut out
// (world/far_cells.h). Their graphics are made a few milliseconds' worth a frame, with their meshes moved onto the next
// coarser detail's ground toward their outer edge (FarMorph), made again as the viewer moves. Their props are drawn as
// static props, lit by the open sky and the sun.
// Their meshes and the generated chunks' hang skirts from their open edges, hiding the cracks between details.
// BSP-inserts in far cells are drawn from far away: their opaque faces merged into a few meshes, coloured per vertex with
// each texture's average colour in the baked light.
// Placements and batches outside the view's frustum are skipped. No vis. Opaque placements are drawn nearest first, the
// translucent faces after them, the farthest placement first. Those past the loaded chunks go first, in a pass with its
// near plane half the full-detail range out, and the depth is cleared after it, so the far world gets the depth buffer's
// precision to itself.
// Each BSP-insert map is lit again under the world's sky on worker threads (world/relight.h), and its pages and its
// models' ambient light are swapped in when that lands. Until then it shows its own bake. A few run at a time, the nearest
// chunk first.
// -gmx_light_threads N sets the threads, half the CPU's by default. A chunk made again when the anchor moves keeps its light.
// BSP-inserts' LightmappedGeneric, WorldVertexTransition and Lightmapped_4WayBlend materials are drawn with copies of them on
// GMX_World (client/world_shader.h), named gmx_world/<material>. Materials with proxies stay as they are.
// Relit lightmaps leave the sun out: GMX_World draws it over them, shadowed from cascades of the world around the eye drawn
// from the sun (client/sun_shadow_pass.h). Faces of materials on other shaders keep it in their lightmaps, and far meshes
// keep it in their colours. -gmx_baked_sun and -gmx_stock_shaders keep it in all lightmaps as vrad does, and
// -gmx_sun_debug draws how lit each point is by it instead, tinted by its cascade.
// Rays are traced on the GPU where there's a DirectX 11 one (gpu/ray_tracer.h), unless -gmx_cpu_light.
// BSP-inserts placed while the map runs (engine/chunk_streaming.h) are drawn as the world's own are, and a preview of one
// can be drawn see-through.
// Water's surface is drawn only in the view's water pass, not into its own reflection or refraction, and the view's water
// can be the BSP-inserts' (client/bsp_insert_water.h).
// Not drawn yet: decals and overlays.
// -gmx_island_stats logs per frame averages every few seconds (draws, binds, cities in view, time drawing and
// updating, far cells). -gmx_no_island_draw loads BSP-inserts without drawing them

namespace gmx::client
{
	std::expected<void, std::string> InstallBspInsertRenderer();

	/// Water in a BSP-insert placed up close, as a view sees it
	struct SeenWater
	{
		/// Which, as WaterById takes it, until the placements next change
		int id = -1;
		bool eyeIn = false;
		/// From the eye to its surface
		double distance = 0.0;
		/// Its surface's height, in the frame
		double height = 0.0;
		/// Its surface's material
		std::string material;
	};

	/// The water an eye in the frame is in, else the nearest. Main thread
	std::optional<SeenWater> WaterSeenFrom(const math::Vector3d& eye);
	std::optional<SeenWater> WaterById(int id);
	/// Whether a box in the frame reaches into that water, under its surface. Main thread
	bool BoxInWater(int id, const math::Vector3d& mins, const math::Vector3d& maxs);

	/// Main thread, after the chunks update. viewer is the local player, in the world
	void UpdateBspInsertRenderer(const math::Vector3d& viewer);

	/// What lights models on a map's BSP-inserts, read with its graphics. Null until they're loaded. Main thread
	std::shared_ptr<const world::ModelLighting> BspInsertModelLighting(std::string_view map);
	/// Changes whenever any map's BspInsertModelLighting does. Main thread
	std::uint64_t BspInsertLightingVersion();

	/// The current world's sun and sky, HDR or not as drawn: gmx.sky's when set. Main thread
	std::optional<world::SkyLight> WorldSky();

	/// HDRType_t: 0 none, 1 integer, 2 float. Main thread
	int CurrentHdrType();

	/// A sun and sky over the world's own (gmx.sky), until the map changes: BSP-inserts and the ground are lit again by
	/// it, and models. Nullopt goes back to the map's. Main thread
	void SetSkyOverride(std::optional<world::SkyKeys> keys);
	/// The sun and sky in effect as light_environment keys. Main thread
	std::optional<world::SkyKeys> CurrentSkyKeys();
	bool SkyOverridden();

	/// A map drawn see-through where a BSP-insert of it would go, as it looks from far away
	struct BspInsertPreview
	{
		std::string map;
		math::Vector3d origin;
		int quarterTurns = 0;
	};

	/// Nullopt hides it. Main thread
	void SetBspInsertPreview(std::optional<BspInsertPreview> preview);
}
