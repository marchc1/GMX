#pragma once

#include "gmx/patching/patch.h"

// The engine lights a model with the sun only if a trace from the model towards the sun hits a sky surface
// (LightIntensityAndDirectionAtPoint and LightIntensityAndDirectionInBox, emit_skylight). A GMX map's sky brushes
// are gone from collision (engine/bsp_insert_shell.h), so there that trace finds nothing and every model is in shadow.
// On a GMX map, a sun trace that hits nothing has reached the open sky

namespace gmx::engine
{
	class SkyLightPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "sky light"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
