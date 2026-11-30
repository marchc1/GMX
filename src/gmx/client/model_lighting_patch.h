#pragma once

#include "gmx/patching/patch.h"

// The engine lights a model from the main map: the leaf it's in, that leaf's ambient samples, and the world lights the
// leaf's PVS sees (ComputeStaticLightingForCacheEntry, engine.dll 0x1801df970 in 2026.09.17). On an island that's the
// wrong map. A light cache entry on an island is lit from the island's map instead: its leaf, ambient samples and
// lights, placed and turned with it, and the world's sun. The lights go through the engine's own choice of the
// brightest (AddWorldLightToLightingState, 0x1801dd620) with its PVS test off, culled by the island's PVS instead.
// Island lights with a light style are left out. Past island zero's interior and off every island, on a world's own
// ground, a model is lit as over open ground by the world's sun and sky

namespace gmx::client
{
	class ModelLightingPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "model lighting"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};

	/// Main thread, after the island renderer's update. Places the loaded islands' lights in the client frame, and
	/// empties the engine's light cache when they or the frame change
	void UpdateModelLighting();
}
