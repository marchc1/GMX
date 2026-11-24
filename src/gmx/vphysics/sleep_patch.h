#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// IVP's sleep check compares the double position with two reference positions it keeps as float.
// Far out a float can't hold the 1 cm it checks for, and bodies never sleep.
// Past vanilla's range this runs the same verdict with the references kept in double on the side

namespace gmx::vphysics
{
	/// Metres from the origin. Vanilla maps end well inside 1 km
	inline constexpr double FarSleepDistance = 1.0e4;

	struct SleepPatchSites
	{
		std::uintptr_t verdict = 0;

		static std::expected<SleepPatchSites, std::string> Locate(const ModuleImage& image);
	};

	class SleepPrecisionPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics far sleep"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
