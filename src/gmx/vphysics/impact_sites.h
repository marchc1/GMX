#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// vphysics.dll's sites for the fast impact patch (impact_patch.h)

namespace gmx::vphysics::sites
{
	/// IVP_Impact_Solver::do_impact (sub_18008E290 in 2026.09.17; vphysics_srv.so 0xed220 on Linux dev)
	/// The struct offsets in here are left literal on purpose. If the layout moves, this stops matching
	inline constexpr Site SolveImpact = Site("IVP_Impact_Solver::do_impact")
		.WithSignature(Windows64,
			"48 8B C4 44 89 48 20 48 89 50 10 55 53 56 57 48 8D 68 A9 48 81 EC A8 00 00 00 F3 0F 10 15 ?? ?? ?? ?? "
			"48 8B D9 4C 89 60 08 0F 28 CA F3 0F 5C 89 30 01 00 00 4C 89 68 D8 4C 89 70 D0 4C 89 78 C8 "
			"0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 66 41 0F 6E C1 0F 5B C0 F3 0F 59 05 ?? ?? ?? ?? "
			"F3 0F 58 C2 F3 0F 5E C8 F3 0F 10 45 7F F3 0F 58 05 ?? ?? ?? ?? 44 89 41 18 F3 0F 5C D1 "
			"F3 0F 59 05 ?? ?? ?? ?? 44 0F 5A CA F3 0F 11 01 48 8B 81 10 01 00 00 48 89 02 48 8B 81 18 01 00 00 "
			"48 89 42 08 48 8B 81 10 01 00 00 48 8B 48 10 FF 81 94 00 00 00 48 8B 8B 10 01 00 00 48 8D 81 90 "
			"00 00 00 48 89 43 30 48 8B 83 18 01 00 00 48 05 90 00 00 00 48 89 43 38 F3 0F 10 81 34 01 00 00 "
			"F3 0F 58 81 14 01 00 00 F3 0F 10 89 38 01 00 00 F3 0F 58 89 18 01 00 00 0F 5A D0 F3 0F 10 81 30 "
			"01 00 00 F3 0F 58 81 10 01 00 00 0F 5A D9 F3 0F 11 43 40 66 0F 5A C2 F3 0F 11 43 44 66 0F 5A C3 "
			"F3 0F 11 43 48 48 8B 83 10 01 00 00 F3 0F 10 80 44 01 00 00 F3 0F 58 80 24 01 00 00")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 89 CD 41 54 49 89 F4 53 48 89 FB 48 83 EC 28 48 8D 05 ?? ?? ?? ?? F3 0F 10 A7 30 01 00 00 "
			"66 41 0F 7E E6 F3 0F 58 80 ?? ?? ?? ?? 89 57 18 48 8B 87 10 01 00 00 F3 0F 59 05 ?? ?? ?? ?? F3 0F 11 07 48 89 06 "
			"48 8B 87 18 01 00 00 48 89 46 08 48 8B 87 10 01 00 00 48 8B 40 10 83 80 94 00 00 00 01 48 8B 97 10 01 00 00 "
			"48 8B 87 18 01 00 00 48 8D B2 90 00 00 00 48 8D 88 90 00 00 00 66 48 0F 6E C6 66 48 0F 6E E9 66 0F 6C C5 0F 29 47 30 "
			"F3 0F 10 82 34 01 00 00 F3 0F 10 8A 14 01 00 00 F3 0F 10 92 30 01 00 00 F3 0F 58 C8 F3 0F 10 82 38 01 00 00 "
			"F3 0F 58 92 10 01 00 00 F3 0F 58 82 18 01 00 00");

	/// The penetration callback reads the PSI length out of IVP_Environment (Linux: CCollisionSolver::inter_penetration)
	inline constexpr Site PsiTime = Site("IVP_Environment delta_PSI_time")
		.WithSignature(Windows64,
			"48 8B 45 30 48 8B CE 48 89 9C 24 ?? ?? ?? ?? 48 89 BC 24 ?? ?? ?? ?? 0F 29 74 24 40 F2 0F 10 B0 {psiTime:i32}")
		.WithSignature(LinuxDev64, "49 8B 44 24 30 4C 89 4D C0 4C 89 55 B0 F2 0F 5A 80 {psiTime:i32} 49 8B 02");

	// IVP_Impact_Solver
	inline constexpr Value<std::ptrdiff_t> ImpactElasticity =
		Value<std::ptrdiff_t>("IVP_Impact_Solver elasticity").With(Windows64, 0x130).With(LinuxDev64, 0x130);
	inline constexpr Value<std::ptrdiff_t> ImpactBodies = Value<std::ptrdiff_t>("IVP_Impact_Solver cores").With(Windows64, 0x110).With(LinuxDev64, 0x110);
	inline constexpr Value<std::ptrdiff_t> ImpactNormal = Value<std::ptrdiff_t>("IVP_Impact_Solver normal").With(Windows64, 0x140).With(LinuxDev64, 0x140);
}
