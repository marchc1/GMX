#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// vphysics.dll's sites for the object creation patch (creation_patch.h)

namespace gmx::vphysics::sites
{
	/// sub_18001B340 in 2026.09.17
	inline constexpr Site CreatePhysicsObject = Site("CreatePhysicsObject")
		.WithSignature(Windows64,
			"48 89 5C 24 08 48 89 6C 24 10 56 57 41 55 41 56 41 57 48 81 EC B0 01 00 00 48 8B B4 24 ?? ?? ?? ?? "
			"49 8B D9 41 8B E8 4C 8B FA 4C 8B E9 45 85 C0")
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 41 56 41 55 41 89 D5 41 54 49 89 CC 53 4C 89 CB 48 81 EC 98 01 00 00 8B 45 10 85 D2");
	/// sub_18001B6F0 in 2026.09.17
	inline constexpr Site CreatePhysicsSphere = Site("CreatePhysicsSphere")
		.WithSignature(Windows64,
			"48 8B C4 48 89 58 08 48 89 68 18 48 89 70 20 57 48 81 EC 40 01 00 00 0F 29 70 E8 48 8D 54 24 60 48 8B F9")
		.WithSignature(LinuxDev64,
			"55 0F 28 F0 48 89 E5 41 57 0F 28 DE 41 56 F3 0F 59 DE 49 89 FE 48 89 CF 41 55 4C 8D BD 00 FF FF FF 41 89 F5");

	/// objectparams_t::pGameData
	inline constexpr Value<std::ptrdiff_t> ParamsGameData = Value<std::ptrdiff_t>("objectparams_t::pGameData").With(Windows64, 0x28).With(LinuxDev64, 0x28);
}
