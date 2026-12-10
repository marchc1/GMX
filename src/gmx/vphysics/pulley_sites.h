#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// vphysics.dll's Havana constraint layouts for far pulleys (pulley_points.h)

namespace gmx::vphysics::sites
{
	/// hk_Constraint's client data: the vphysics constraint that owns it
	inline constexpr Value<std::ptrdiff_t> HkConstraintOwner =
		Value<std::ptrdiff_t>("hk_Constraint client data").With(Windows64, 0x28).With(LinuxDev64, 0x28);
	/// hk_Pulley_Constraint's two pulley points, three floats each
	inline constexpr Value<std::ptrdiff_t> HkPulleyFirstPoint =
		Value<std::ptrdiff_t>("hk_Pulley_Constraint first pulley point").With(Windows64, 0x50).With(LinuxDev64, 0x50);
	inline constexpr Value<std::ptrdiff_t> HkPulleySecondPoint =
		Value<std::ptrdiff_t>("hk_Pulley_Constraint second pulley point").With(Windows64, 0x60).With(LinuxDev64, 0x60);
}
