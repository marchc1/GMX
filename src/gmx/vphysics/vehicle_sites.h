#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// vphysics.dll's sites for the far vehicles patch (vehicle_patch.h)

namespace gmx::vphysics::sites
{
	/// IVP_Actuator_Force::do_simulation_controller: returns early on a zero force, then works out both anchors'
	/// world positions from their cores' PSI matrices
	inline constexpr Site ForceSimulate = Site("IVP_Actuator_Force::do_simulation_controller")
		.WithSignature(Windows64,
			"48 8B C4 48 89 58 18 4C 89 70 20 55 48 8D 68 A1 48 81 EC B0 00 00 00 0F 29 70 E8 0F 57 C0 "
			"F3 0F 10 B1 D0 00 00 00 4C 8B F2 0F 5A F6 48 8B D9 66 0F 2E F0 0F 84 ?? ?? ?? ?? 48 89 70 08 "
			"48 8D 51 50 48 89 78 10 4C 8D 45 07 48 8B 41 30 48 8B B8 E8 00 00 00 48 8B 81 80 00 00 00")
		// Linux: the force is at +0xC8
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 53 48 81 EC 98 00 00 00 F3 0F 10 87 C8 00 00 00 48 89 B5 40 FF FF FF 0F 2F 05 ?? ?? ?? ?? "
			"F3 0F 11 85 4C FF FF FF 75 ?? 48 81 C4 98 00 00 00 5B 41 5C 41 5D 41 5E 41 5F 5D C3 66 2E 0F 1F 84 00 00 00 00 00 "
			"48 8B 47 30 4C 8D 7D 90 48 89 FB 48 8D 77 50 4C 89 FA 4C 8D 75 B0 4C 8B A8 E8 00 00 00 48 8B 87 80 00 00 00");

	/// CPhysics_Airboat::do_simulation_controller: caches the body's core, then its rays from the PSI matrix
	inline constexpr Site AirboatSimulate = Site("CPhysics_Airboat::do_simulation_controller")
		.WithSignature(Windows64,
			"48 8B C4 48 89 50 10 53 56 57 41 56 41 57 48 81 EC 80 04 00 00 48 8B D9 48 89 68 18 4C 89 60 D0 "
			"4C 8B F2 48 8B 41 50 48 8B 88 E8 00 00 00 48 89 4B 30 48 8D B9 90 00 00 00 48 81 C1 40 01 00 00")
		// Linux: the body at +0x58, its core cached at +0x38 (GCC lays CPhysics_Airboat out 8 bytes further)
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 49 89 F6 41 55 4C 8D AD 90 FC FF FF 41 54 49 89 FC 53 48 8D 9D 90 FB FF FF 48 81 EC 48 04 00 00 "
			"48 8B 47 58 48 8B B8 E8 00 00 00 4C 8D BF 90 00 00 00 49 89 7C 24 38 48 81 C7 40 01 00 00 E8");
	/// its body
	inline constexpr Value<std::ptrdiff_t> AirboatBody = Value<std::ptrdiff_t>("CPhysics_Airboat body").With(Windows64, 0x50).With(LinuxDev64, 0x58);

	// IVP_Actuator_Force: each anchor's object, and the anchor's position in its core (IVP_U_Float_Point)
	inline constexpr Value<std::ptrdiff_t> ActuatorFirstObject =
		Value<std::ptrdiff_t>("IVP_Actuator_Force first object").With(Windows64, 0x30).With(LinuxDev64, 0x30);
	inline constexpr Value<std::ptrdiff_t> ActuatorSecondObject =
		Value<std::ptrdiff_t>("IVP_Actuator_Force second object").With(Windows64, 0x80).With(LinuxDev64, 0x80);
	inline constexpr Value<std::ptrdiff_t> ActuatorSecondCorePosition =
		Value<std::ptrdiff_t>("IVP_Actuator_Force second anchor's position in its core").With(Windows64, 0xA0).With(LinuxDev64, 0xA0);
}
