#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// server.dll's sites for the far weapons patch (weapons_patch.h)

namespace gmx::server::sites
{
	/// CBasePlayer's vtable: ItemPostFrame. sub_1802FF630: GetActiveWeapon() and friends through the vtable
	inline constexpr Site ItemPostFrame = Site("CBasePlayer::ItemPostFrame")
		.InVTable("CBasePlayer")
		.WithSlot(Windows64, 0xE80 / 8)
		.WithSignature(Windows64, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 01 48 8B F9 FF 90")
		.WithSlot(LinuxDev64, 466)
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 53 48 89 FB 48 83 EC 18 4C 8B 25 ?? ?? ?? ?? 45 8B AC 24 ?? ?? ?? ?? "
			"45 85 ED 0F 85 ?? ?? ?? ?? 48 8B 03");
	/// CHL2_Player::ItemPostFrame: BaseClass::ItemPostFrame(), then the use-deny sound
	inline constexpr Site Hl2ItemPostFrame = Site("CHL2_Player::ItemPostFrame")
		.InVTable("CHL2_Player")
		.WithSlot(Windows64, 0xE80 / 8)
		.WithSignature(Windows64, "40 53 48 83 EC 20 48 8B D9 E8 {base:rel32}")
		.WithSlot(LinuxDev64, 466)
		.WithSignature(LinuxDev64, "55 48 89 E5 53 48 89 FB 48 83 EC 08 E8 {base:rel32} 80 BB");

	/// CPhysGunControllerPoint::Simulate: copies the shadow params from the controller, then ComputeShadowControl
	inline constexpr Site PhysgunSimulate = Site("CPhysGunControllerPoint::Simulate")
		.InVTable("CPhysGunControllerPoint")
		.WithSlot(Windows64, 0)
		.WithSignature(Windows64, "48 8B C4 48 89 58 08 48 89 78 10 55 48 8D 68 B1 48 81 EC A0 00 00 00")
		.WithSlot(LinuxDev64, 0)
		.WithSignature(LinuxDev64,
			"55 BE 01 00 00 00 48 89 E5 41 57 41 56 49 89 CE 41 55 4D 89 C5 41 54 49 89 FC 48 89 D7 53 48 89 D3");
	/// IPhysicsObject::ComputeShadowControl, a slot later under Itanium (two destructor slots)
	inline constexpr Site ComputeShadowControlCall = Site("ComputeShadowControl call")
		.WithSignature(Windows64, "FF 90 40 02 00 00")
		.WithSignature(LinuxDev64, "FF 90 48 02 00 00");
	// CWeaponPhysGun's controller, and the target position in it
	inline constexpr Value<std::ptrdiff_t> ControllerOffset =
		Value<std::ptrdiff_t>("CWeaponPhysGun: its CPhysGunControllerPoint").With(Windows64, 0x18C0).With(LinuxDev64, 0x1908);
	inline constexpr Value<std::ptrdiff_t> TargetOffset = Value<std::ptrdiff_t>("CPhysGunControllerPoint: its target").With(Windows64, 0x1C).With(LinuxDev64, 0x1C);

	/// CGrabController (+use and the gravity gun): Simulate copies m_shadow, then ComputeShadowControl
	inline constexpr Site GrabSimulate = Site("CGrabController::Simulate")
		.InVTable("CGrabController")
		.WithSlot(Windows64, 0)
		.WithSignature(Windows64, "48 8B C4 48 89 70 20 41 56 48 81 EC A0 00 00 00 0F 10 41 20 48 8B F1 4D 8B F0")
		.WithSlot(LinuxDev64, 0)
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 4D 89 C7 41 56 41 55 49 89 D5 41 54 49 89 FC 53 48 83 EC 78 48 8B 47 20");
	inline constexpr Value<std::ptrdiff_t> GrabTargetOffset = Value<std::ptrdiff_t>("CGrabController: its target").With(Windows64, 0x20).With(LinuxDev64, 0x20);

	inline constexpr Site PickupUse = Site("CPlayerPickupController::Use")
		.InVTable("CPlayerPickupController")
		.WithSlot(Windows64, 0x318 / 8)
		.WithSlot(LinuxDev64, 100);
	/// In it: m_grabController.UpdateObject(m_pPlayer, 12)
	inline constexpr Site UpdateObjectCall = Site("CPlayerPickupController::Use's CGrabController::UpdateObject call")
		.WithSignature(Windows64, "48 8D 8F ?? ?? ?? ?? 0F 28 D6 E8 {updateObject:rel32}")
		// GCC: 12.0f into xmm0, the controller in rdi
		.WithSignature(LinuxDev64, "F3 0F 10 05 ?? ?? ?? ?? 4C 89 F7 48 89 C6 E8 {updateObject:rel32} 8B 83");

	/// CGMOD_Player::PlayerUse: if ((m_afButtonPressed | ...) & IN_USE)
	inline constexpr Site PlayerUse = Site("CGMOD_Player::PlayerUse")
		.InVTable("CGMOD_Player")
		.WithSlot(Windows64, 0xEA8 / 8)
		.WithSignature(Windows64, "40 53 48 83 EC 60 8B 81 ?? ?? ?? ?? 48 8B D9 0B 81 ?? ?? ?? ?? 0B 81 ?? ?? ?? ?? A8 20")
		.WithSlot(LinuxDev64, 471)
		.WithSignature(LinuxDev64, "8B 87 ?? ?? ?? ?? 0B 87 ?? ?? ?? ?? 0B 87 ?? ?? ?? ?? A8 20 75 0A C3");
}
