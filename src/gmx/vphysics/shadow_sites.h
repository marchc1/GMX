#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// vphysics.dll's sites for the shadow and player controller targets (shadow_patch.h)

namespace gmx::vphysics::sites
{
	/// sub_1800208E0 in 2026.09.17: the old target (+8) and rotation (+0x28) kept, then the new one converted
	inline constexpr Site ShadowUpdate = Site("CShadowController::Update")
		.WithSignature(Windows64,
			"48 89 5C 24 08 57 48 83 EC 60 F3 0F 10 52 04 48 8B F9 F3 0F 10 05 ?? ?? ?? ?? F3 0F 59 02 0F 29 74 24 50 "
			"0F 10 71 18 0F 5A C0 0F 29 7C 24 40 0F 10 79 08 44 0F 29 44 24 30 44 0F 10 41 38 44 0F 29 4C 24 20 "
			"44 0F 10 49 28 F2 0F 11 41 08")
		// Linux: the old target at +0x10, rotation at +0x30 (GCC lays the controller out 8 bytes further)
		.WithSignature(LinuxDev64,
			"55 0F 28 E8 48 89 E5 53 48 89 FB 48 89 D7 48 83 EC 48 48 8D 05 ?? ?? ?? ?? F2 0F 10 73 38 F2 0F 10 63 48 F2 0F 11 75 C0 "
			"F2 0F 10 5B 40 F3 0F 10 30 F2 0F 11 65 B8 F3 0F 10 26 F2 0F 11 5D D0 F2 0F 10 43 10");
	/// ...and its end: m_pObject->Wake()
	inline constexpr Site ShadowUpdateWake = Site("CShadowController::Update's wake")
		.WithSignature(Windows64, "48 8B 8F B8 00 00 00 48 8B 01 FF 90 C0 00 00 00")
		// Linux: a tail call
		.WithSignature(LinuxDev64, "48 8B BB C0 00 00 00 48 8B 5D F8 48 8B 07 48 8B 80 C8 00 00 00 C9 FF E0");

	// CShadowController
	inline constexpr Value<std::ptrdiff_t> ShadowTargetPosition =
		Value<std::ptrdiff_t>("CShadowController target position").With(Windows64, 0x8).With(LinuxDev64, 0x10);
	inline constexpr Value<std::ptrdiff_t> ShadowObject = Value<std::ptrdiff_t>("CShadowController::m_pObject").With(Windows64, 0xB8).With(LinuxDev64, 0xC0);
	/// IPhysicsObject::Wake, as a byte offset into the vtable
	inline constexpr Value<std::ptrdiff_t> WakeSlot =
		Value<std::ptrdiff_t>("IPhysicsObject::Wake vtable offset").With(Windows64, 0xC0).With(LinuxDev64, 0xC8);

	/// sub_180020640: the target converted through float metres, compared with the old one, and only then taken
	inline constexpr Site PlayerUpdate = Site("CPlayerController::Update")
		.WithSignature(Windows64,
			"48 8B C4 48 89 58 18 48 89 68 20 57 48 83 EC 70 0F 29 70 E8 0F 28 E3 0F 29 78 D8 0F 57 DB 44 0F 29 40 C8 "
			"0F 57 F6 F3 44 0F 10 05 ?? ?? ?? ?? 49 8B F8 44 0F 29 48 B8 41 0F 28 C0 F3 0F 59 02")
		.WithSignature(LinuxDev64,
			"48 8D 05 ?? ?? ?? ?? 55 0F 28 F8 F2 44 0F 10 15 ?? ?? ?? ?? 48 89 E5 41 56 49 89 D6 41 55 41 54 4D 89 C4 53 F3 0F 10 18 48 89 FB");
	/// ...and the target in the ground's space: m_pGround's core matrix vimult4(target, groundPosition)
	inline constexpr Site PlayerGroundSpace = Site("CPlayerController::Update's ground")
		.WithSignature(Windows64,
			"48 8B 40 10 4C 8D 43 78 48 8D 53 50 48 8B 88 E8 00 00 00 48 81 C1 90 00 00 00 E8 {toGroundSpace:rel32}")
		// Linux: a tail jump, m_groundPosition at +0x80
		.WithSignature(LinuxDev64,
			"48 8B 40 10 48 8D 93 80 00 00 00 4C 89 EE 5B 41 5C 41 5D 48 8B B8 E8 00 00 00 41 5E 5D 48 81 C7 90 00 00 00 E9 {toGroundSpace:rel32}");

	// CPlayerController
	inline constexpr Value<std::ptrdiff_t> PlayerObject = Value<std::ptrdiff_t>("CPlayerController::m_pObject").With(Windows64, 0x10).With(LinuxDev64, 0x18);
	inline constexpr Value<std::ptrdiff_t> PlayerGround = Value<std::ptrdiff_t>("CPlayerController::m_pGround").With(Windows64, 0x28).With(LinuxDev64, 0x30);
	inline constexpr Value<std::ptrdiff_t> PlayerSecondsToArrival =
		Value<std::ptrdiff_t>("CPlayerController::m_secondsToArrival").With(Windows64, 0x40).With(LinuxDev64, 0x48);
	inline constexpr Value<std::ptrdiff_t> PlayerTarget =
		Value<std::ptrdiff_t>("CPlayerController::m_targetPosition").With(Windows64, 0x50).With(LinuxDev64, 0x60);
	inline constexpr Value<std::ptrdiff_t> PlayerGroundPosition =
		Value<std::ptrdiff_t>("CPlayerController::m_groundPosition").With(Windows64, 0x78).With(LinuxDev64, 0x80);
	/// CPhysicsObject's IVP object
	inline constexpr Value<std::ptrdiff_t> PhysicsObjectIvp = Value<std::ptrdiff_t>("CPhysicsObject::m_pObject").With(Windows64, 0x10).With(LinuxDev64, 0x10);
}
