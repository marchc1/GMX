#pragma once

#include "gmx/patching/site.h"

// vphysics.dll's sites for the far constraints patch (constraint_solver_patch.h). The pair's cores and their origins
// are read through sites::CoreOrigins (vphysics_binary_sites.h), searched for inside the solve

namespace gmx::vphysics::sites
{
	/// hk_Local_Constraint_System::apply_effector_PSI (sub_18003C780 in 2026.09.17), through its first field read
	inline constexpr Site ConstraintSystemSolve = Site("hk_Local_Constraint_System solve")
		.WithSignature(Windows64, "40 55 53 41 55 48 8D AC 24 ?? ?? ?? ?? B8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 2B E0 80 79 ?? 00 48 8B D9")
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 49 89 FF 41 56 41 55 41 54 49 89 F4 53 48 81 EC ?? ?? ?? ?? 80 7F ?? 00");

	/// Its penetration push walking the bodies: the count, then the array
	inline constexpr Site ConstraintSystemBodies = Site("constraint system bodies")
		.WithSignature(Windows64,
			"0F B7 53 {bodyCount:u8} 48 83 EA 01 0F 28 D0 41 0F 28 CA F2 0F 58 D2 F2 41 0F 59 D0 78 ?? 48 8B 43 {bodies:u8} 4C 8D 04 D0")
		.WithSignature(LinuxDev64,
			"41 0F B7 57 {bodyCount:u8} F2 0F 10 8D ?? ?? ?? ?? 66 0F 28 D0 8D 42 FF 85 D2 0F 84 ?? ?? ?? ?? 49 8B 4F {bodies:u8} 66 0F EF E4 48 98");

	/// Its setup loop over the constraints: the array, then the count
	inline constexpr Site ConstraintSystemConstraints = Site("constraint system constraints")
		.WithSignature(Windows64,
			"48 8B 43 {constraints:u8} 41 0F 28 DC 4C 8B C7 F3 44 0F 11 64 24 20 49 8B D6 48 89 7C 35 C0 48 8B 0C 06 48 8B 01 FF 50 18 "
			"48 63 C8 41 FF C7 0F B7 43 {constraintCount:u8} 48 8D")
		// GCC: each constraint's setup is slot 4, its destructor taking two
		.WithSignature(LinuxDev64,
			"49 8B 47 {constraints:u8} 4D 89 2C DE 0F 28 C1 4C 89 EA 4C 89 E6 48 8B 3C D8 48 83 C3 01 48 8B 07 FF 50 20 "
			"F3 0F 10 0D ?? ?? ?? ?? 48 98 49 01 C5 41 0F B7 47 {constraintCount:u8} 39 D8");
}
