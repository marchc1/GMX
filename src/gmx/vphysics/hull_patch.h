#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// IVP's hull manager adds up how far an object has moved, in float, and only rebases it every 10 s.
// After a long teleport or fast travel the total is big enough that small moves round away. IVP stops rechecking
// the object's collision pairs and it falls through whatever it lands on.
// This asks IVP's own reset to run early, once the total passes what vanilla can reach in 10 s

namespace gmx::vphysics
{
	/// Metres. Vanilla's 4000 in/s for 10 s is about 1 km
	inline constexpr double HullResetDistance = 1.0e4;

	constexpr bool NeedsHullReset(double accumulated, double extra)
	{
		return accumulated + extra > HullResetDistance;
	}

	struct HullPatchSites
	{
		std::uintptr_t coreBeam = 0;
		std::uintptr_t hullUpdate = 0;

		static std::expected<HullPatchSites, std::string> Locate(const ModuleImage& image);
	};

	class HullPrecisionPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics hull precision"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
