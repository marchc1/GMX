#pragma once

#include "gmx/patching/patch.h"

// With r_farz -1 and no farz from the map's fog, the far clipping plane is r_mapextents x sqrt(3): 28,378 units at
// its default, about 720 m. A GMX world reaches much further, so there the default becomes twice the world's far range,
// at least 2^20 units (26.6 km). On a GMX map it's 2^20 units.
// r_farz, the fog's farz and CalcView's zfar still win, as they do over the stock default

namespace gmx::client
{
	class FarPlanePatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "client far plane"; }
		std::string_view Module() const override { return "client.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
