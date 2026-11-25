#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// A vehicle's downforce and extra gravity are IVP force actuators that push the body away from a point 1e8 m above
// the world origin, which near the origin is straight down. At 2^33 in (2.2e8 m) that's mostly sideways.
// Far out, for the length of the push, the point is 1e8 m above the body instead.
// The airboat's pontoons are game traces from float positions. Far out its controller runs with its core next to the
// origin and its traces in a query frame there

namespace gmx::vphysics
{
	struct VehicleSites
	{
		/// IVP_Actuator_Force::do_simulation_controller
		std::uintptr_t forceSimulate = 0;
		/// CPhysics_Airboat::do_simulation_controller
		std::uintptr_t airboatSimulate = 0;

		static std::expected<VehicleSites, std::string> Locate(const ModuleImage& image);
	};

	class VehiclePatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics far vehicles"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
