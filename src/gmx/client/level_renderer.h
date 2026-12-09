#pragma once

#include "gmx/level/surface_patches.h"
#include "gmx/math/vector.h"

#include <expected>
#include <optional>
#include <string>

// The world of a GMX map (level/level.h) drawn by GMX after the map's own world lists: the tiles' meshes merged into
// static meshes, one for each material and lightmap page in a square of tiles, and the instances as static props
// (client/static_props.h). The heightfield is a quadtree over its columns: the nearer a node, the more it gives way to
// its children, each read from every 2^level-th sample. Node meshes are made as they're needed, a few a frame, and the
// least recently drawn let go past a budget. A map with a LOD tree (gmxmap::LodNode) draws a node as its own simplified
// meshes once the eye is past its switch distance, and its children nearer, its tiles' meshes batched by level 1 node.
// Water's reflections and refractions switch sooner. A sea is a water quad over each drawn node that dips under it, facing up
// or down by which side the eye is on, drawn in the view's water surface pass. Tiles and nodes outside the view's
// frustum are skipped, and in a view of one side of its water (the engine's reflection and refraction), those wholly on
// the other side.
// Light is what vrad baked into the map (level::Light), in the range the material system draws: the columns' lightmaps
// and the meshes' charts packed into lightmap pages, a bumped one's four maps side by side as the engine lays them out,
// and coarser ground nodes a luxel per vertex, the level below's light filtered as a mip is, without bump maps. Light
// styles are added up, each as if it's on. Instances take the baked ambient light at the middle of their bounds. A map without baked light
// is drawn as the engine draws an unlit map: the white lightmap pages, and the instances fullbright.
// Decals and shadows go over the surfaces (client/world_overlays.h). Flashlights, projected textures and the dynamic
// lights that light the world light them as the engine lights a BSP's: the meshes and ground they reach drawn again in
// the material system's flashlight mode, a dynamic light as six flashlights from its middle with the engine's falloff,
// constant -minlight and quadratic minlight * radius^2

namespace gmx::client
{
	std::expected<void, std::string> InstallLevelRenderer();

	/// Main thread, once a frame: makes the current map's graphics when it changes
	void UpdateLevelRenderer();

	/// HDRType_t: 0 none, 1 integer, 2 float. Main thread
	int CurrentHdrType();

	/// How far ViewClearance looks
	inline constexpr double ViewClearanceReach = 131072.0;

	/// The last view the map was drawn into, not a reflection or refraction
	struct ViewClearance
	{
		/// In the frame
		math::Vector3f eye;
		/// To the nearest of the map's drawn world, by its boxes, ViewClearanceReach at most
		double distance = 0.0;
	};

	/// Main thread
	std::optional<ViewClearance> LastViewClearance();

	/// Where the current map's light is on its lightmap pages. Null before its graphics are made. Main thread
	const level::LightLayout* CurrentLightLayout();

	/// Binds a lightmap page for what's drawn next with material, the engine's white page for page -1. Main thread
	void BindLightPage(void* context, void* material, int page);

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
	/// How far an eye can be from the last view's and still go by what that view saw of the seas
	inline constexpr double SeaSightMove = 512.0;
	/// False when the last view the map was drawn into, from near an eye in the frame, had no sea's surface in or near
	/// it. Main thread
	bool SeaMaybeInView(const math::Vector3d& eye);
	/// Whether a box in the frame reaches into that sea, under its surface. Main thread
	bool BoxInSea(int id, const math::Vector3d& mins, const math::Vector3d& maxs);
}
