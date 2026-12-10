#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// vphysics.dll's sites for the far sleep patch (sleep_patch.h). The IVP_Core fields others read too are in ivp_sites.h

namespace gmx::vphysics::sites
{
	/// IVP_Core::calc_movement_state's verdict (sub_180077220 in 2026.09.17), through its first reference reads. IVP_Time
	/// is passed in rdx on Windows and in xmm0 on Linux: the hook takes it as the struct it is
	inline constexpr Site SleepVerdict = Site("IVP sleep verdict")
		.WithSignature(Windows64,
			"48 83 EC 18 F3 0F 10 81 30 02 00 00 66 48 0F 6E EA F2 0F 10 99 50 01 00 00 F2 0F 10 91 58 01 00 00 "
			"F2 0F 10 89 60 01 00 00 F2 0F 10 25 ?? ?? ?? ?? 0F 5A C0 0F 29 34 24 F2 0F 5C D8 F3 0F 10 81 34 02 00 00")
		.WithSignature(LinuxDev64,
			"66 44 0F 28 E8 F2 0F 10 87 50 01 00 00 66 0F EF D2 F3 0F 5A 97 30 02 00 00 F2 44 0F 10 A7 58 01 00 00 "
			"66 0F EF DB F3 0F 5A 9F 38 02 00 00");

	// IVP_Core's rotations and its movement state's references
	inline constexpr Value<std::ptrdiff_t> IvpCoreRotationLastPsi =
		Value<std::ptrdiff_t>("IVP_Core::q_world_f_core_last_psi").With(Windows64, 0x180).With(LinuxDev64, 0x180);
	inline constexpr Value<std::ptrdiff_t> IvpCoreRotationNextPsi =
		Value<std::ptrdiff_t>("IVP_Core::q_world_f_core_next_psi").With(Windows64, 0x1A0).With(LinuxDev64, 0x1A0);
	inline constexpr Value<std::ptrdiff_t> IvpCoreShortTermTime =
		Value<std::ptrdiff_t>("IVP_Core short term reference time").With(Windows64, 0x200).With(LinuxDev64, 0x200);
	inline constexpr Value<std::ptrdiff_t> IvpCoreLongTermTime =
		Value<std::ptrdiff_t>("IVP_Core long term reference time").With(Windows64, 0x208).With(LinuxDev64, 0x208);
	inline constexpr Value<std::ptrdiff_t> IvpCoreShortTermRotation =
		Value<std::ptrdiff_t>("IVP_Core short term reference rotation").With(Windows64, 0x210).With(LinuxDev64, 0x210);
	inline constexpr Value<std::ptrdiff_t> IvpCoreLongTermRotation =
		Value<std::ptrdiff_t>("IVP_Core long term reference rotation").With(Windows64, 0x220).With(LinuxDev64, 0x220);
	inline constexpr Value<std::ptrdiff_t> IvpCoreShortTermPosition =
		Value<std::ptrdiff_t>("IVP_Core short term reference position").With(Windows64, 0x230).With(LinuxDev64, 0x230);
	inline constexpr Value<std::ptrdiff_t> IvpCoreLongTermPosition =
		Value<std::ptrdiff_t>("IVP_Core long term reference position").With(Windows64, 0x240).With(LinuxDev64, 0x240);

	/// IVP_Environment: the minimum calm interval
	inline constexpr Value<std::ptrdiff_t> IvpEnvironmentCalmInterval =
		Value<std::ptrdiff_t>("IVP_Environment minimum calm interval").With(Windows64, 0xC8).With(LinuxDev64, 0xC8);
}
