#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// vphysics.dll's sites for the hull precision patch (hull_patch.h)

namespace gmx::vphysics::sites
{
	/// IVP_Core::beam (sub_18009A870 in 2026.09.17), through the time lookup at environment + 0x188 (+ 0x190 on Linux, whose
	/// IVP_Environment is 8 bytes longer before it). Linux: IVP_Calc_Next_PSI_Solver::set_transformation(core, q, p, optimize)
	inline constexpr Site CoreBeam = Site("IVP_Core beam")
		.WithSignature(Windows64,
			"48 8B C4 48 89 58 10 48 89 70 18 57 41 54 41 55 41 56 41 57 48 81 EC A0 00 00 00 4C 8B 71 10 48 8B F2 "
			"0F 29 70 C8 4C 8B F9 0F 29 78 B8 49 8B CE 44 0F 29 40 A8 45 8B E9 49 8B 96 88 01 00 00 49 8B F8 "
			"F2 41 0F 10 B6 88 01 00 00 E8")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 49 89 FD 41 54 49 89 F4 53 48 89 D3 48 83 EC 78 4C 8B 77 10 89 8D 78 FF FF FF "
			"F2 41 0F 10 86 90 01 00 00 4C 89 F7");

	/// The per-PSI hull manager update over a list of hulls (sub_18009A690), count at +2 and array at +8.
	/// Linux: IVP_Calc_Next_PSI_Solver::commit_all_hull_managers(environment, hulls)
	inline constexpr Site HullUpdate = Site("IVP hull manager update")
		.WithSignature(Windows64,
			"48 89 5C 24 20 41 54 41 56 41 57 48 83 EC 40 0F B7 42 02 4C 8D 7A 08 0F 29 7C 24 20 4C 8B F1 "
			"F2 0F 10 3D ?? ?? ?? ?? 48 89 6C 24 60 48 8D 68 FF 44 8D 60 FF 48 83 FD 01 0F 8E")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 49 89 FE 41 55 41 54 53 48 83 EC 28 0F B7 4E 02 48 89 75 C0 8D 51 FF 89 4D B4 83 FA 01");

	// IVP_Hull_Manager
	inline constexpr Value<std::ptrdiff_t> HullAccumulated =
		Value<std::ptrdiff_t>("IVP_Hull_Manager accumulated movement").With(Windows64, 0x18).With(LinuxDev64, 0x18);
	inline constexpr Value<std::ptrdiff_t> HullResetTime = Value<std::ptrdiff_t>("IVP_Hull_Manager reset time").With(Windows64, 0x1C).With(LinuxDev64, 0x1C);
	/// The synapse list's smallest value, and its first entry
	inline constexpr Value<std::ptrdiff_t> HullMinimum = Value<std::ptrdiff_t>("IVP_Hull_Manager list minimum").With(Windows64, 0x30).With(LinuxDev64, 0x30);
	inline constexpr Value<std::ptrdiff_t> HullFirst =
		Value<std::ptrdiff_t>("IVP_Hull_Manager list first entry").With(Windows64, 0x38).With(LinuxDev64, 0x38);

	// the list sub_18009A690 walks
	inline constexpr Value<std::ptrdiff_t> HullListCount = Value<std::ptrdiff_t>("hull update list count").With(Windows64, 0x2).With(LinuxDev64, 0x2);
	inline constexpr Value<std::ptrdiff_t> HullListArray = Value<std::ptrdiff_t>("hull update list array").With(Windows64, 0x8).With(LinuxDev64, 0x8);
}
