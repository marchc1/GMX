#pragma once

#include "gmx/patching/site.h"

#include <string_view>

// server.dll's sites for the coordinate limit patch (coord_limit_patch.h)

namespace gmx::server::sites
{
	/// The Lua SetPos range check: limit * 8 against the new position's x. Entity:SetPos and Vehicle:SetPos both have it,
	/// so it's a pattern for every match rather than a Site
	inline constexpr Value<std::string_view> SetPosLimitPattern = Value<std::string_view>("SetPos range check")
		.With(Windows64, "F3 0F 10 05 {limit:rel32} 48 8B F8 F3 0F 59 05 {scale:rel32} F3 0F 10 18")
		// GCC: scale * limit, the vector in rbx
		.With(LinuxDev64, "48 8D 15 {limit:rel32} F3 0F 10 1D {scale:rel32} F3 0F 10 03 F3 0F 10 4B 04 F3 0F 59 1A");

	/// Where GCC compiled the other SetPos's check differently (the vector in r12): searched as well where it's known
	inline constexpr Value<std::string_view> OtherSetPosLimitPattern = Value<std::string_view>("SetPos range check, other form")
		.With(LinuxDev64,
			"F3 0F 10 1D {scale:rel32} 49 89 C4 48 8D 05 {limit:rel32} F3 41 0F 10 04 24 F3 41 0F 10 4C 24 04 "
			"F3 41 0F 10 54 24 08 F3 0F 59 18");
}
