#pragma once

#include "gmx/patching/patch.h"

// The engine lights a model from the main map: the leaf it's in, that leaf's ambient samples, and the world lights the
// leaf's PVS sees (ComputeStaticLightingForCacheEntry, engine.dll 0x1801df970 in 2026.09.17). On a BSP-insert that's the
// wrong map. A light cache entry on a BSP-insert is lit from the BSP-insert's map instead: its leaf, ambient samples and
// lights, placed and turned with it, and the world's sun. The lights go through the engine's own choice of the
// brightest (AddWorldLightToLightingState, 0x1801dd620) with its PVS test off, culled by the BSP-insert's PVS instead.
// BSP-insert lights with a light style are left out. Off every BSP-insert, on a world's own ground, a model is lit as over open
// ground by the world's sun and sky.
// On a GMX map (level/level.h) a model gets the open ground's cube with each face's sky cut to what a few traces from it
// find open that way (level::AmbientCubeOf) and the light bounced there (level::BounceProbes), the map's sun as the
// engine's sun light, and its lamps as the engine's
// lights (world::ExportedLight). The engine checks that sun reaches the model by looking for the sky, and a trace through
// the map that hits nothing finds it (engine::SkyOnMiss)

namespace gmx::client
{
	class ModelLightingPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "model lighting"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};

	/// Main thread, after the BSP-insert renderer's update. Places the loaded BSP-inserts' lights in the client frame, and
	/// empties the engine's light cache when they or the frame change
	void UpdateModelLighting();
}
