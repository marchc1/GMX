#pragma once

#include "gmx/patching/site.h"

// server.dll's sites for the far simulation patch (simulation_patch.h)

namespace gmx::server::sites
{
	/// CBaseEntity's vtable: PhysicsSimulate. Skips an entity already simulated this tick, then its move parent first
	inline constexpr Site PhysicsSimulate = Site("CBaseEntity::PhysicsSimulate")
		.InVTable("CBaseEntity")
		.WithSlot(Windows64, 0x350 / 8)
		.WithSignature(Windows64,
			"4C 8B DC 49 89 5B 20 55 48 8B EC 48 81 EC 80 00 00 00 48 8B 05 ?? ?? ?? ?? 48 8B D9 8B 48 20 39 8B 88 01 00 00")
		.WithSlot(LinuxDev64, 107)
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 53 48 89 FB 48 83 EC 38 4C 8B 25 ?? ?? ?? ?? 45 8B AC 24 ?? ?? ?? ?? "
			"45 85 ED 0F 85 ?? ?? ?? ?? 4C 8D 3D ?? ?? ?? ?? 49 8B 07 8B 40 20 39 87");
	/// In it: switch (GetMoveType())
	inline constexpr Site MoveTypeSwitch = Site("CBaseEntity::PhysicsSimulate's move type switch")
		.WithSignature(Windows64, "44 0F B6 83 ?? ?? ?? ?? 41 83 F8 0B")
		// GCC's jump table; a second switch comes past the reach searched
		.WithSignature(LinuxDev64, "0F B6 93 ?? ?? ?? ?? 80 FA 0B 77 ?? 48 8D 0D");

	/// CBaseEntity::AcceptInput, which runs an input from the entity's datadesc
	inline constexpr Site AcceptInput = Site("CBaseEntity::AcceptInput")
		.InVTable("CBaseEntity")
		.WithSlot(Windows64, 36)
		.WithSignature(Windows64,
			"48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 20 4C 89 44 24 18 55 41 54 41 55 41 56 41 57 48 8D AC 24 70 FF FF FF")
		// variant_t has a non-trivial copy (its EHANDLE), so it goes by address here too: r8
		.WithSlot(LinuxDev64, 37)
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 49 89 FC 53 48 89 F3 48 81 EC ?? ?? ?? ?? 4C 8D 35 ?? ?? ?? ?? "
			"48 89 95 ?? ?? ?? ?? 48 89 8D ?? ?? ?? ?? 4C 89 85");

	/// CBaseEntity's vtable: GetDataDescMap, `lea rax, map` then `ret`
	inline constexpr Value<int> DataDescSlot = Value<int>("CBaseEntity::GetDataDescMap slot").With(Windows64, 11).With(LinuxDev64, 12);
	inline constexpr Site GetDataDescMap = Site("CBaseEntity::GetDataDescMap")
		.WithSignature(Windows64, "48 8D 05 ?? ?? ?? ?? C3")
		.WithSignature(LinuxDev64, "48 8D 05 ?? ?? ?? ?? C3");

	/// CAI_BaseNPC's vtable: GetEnemies, `mov rax, [rcx + m_pEnemies]` then `ret`
	inline constexpr Site GetEnemies = Site("CAI_BaseNPC::GetEnemies")
		.InVTable("CAI_BaseNPC")
		.WithSlot(Windows64, 0x11B8 / 8)
		.WithSignature(Windows64, "48 8B 81 {enemies:i32} C3")
		.WithSlot(LinuxDev64, 572)
		.WithSignature(LinuxDev64, "48 8B 87 {enemies:i32} C3");

	/// if (!g_pGameRules) return; g_pGameRules->Damage_NoPhysicsForce(info.GetDamageType())
	inline constexpr Site TakeDamage = Site("CBaseEntity::TakeDamage")
		.WithSignature(Windows64,
			"48 89 5C 24 10 48 89 7C 24 18 55 48 8D 6C 24 F0 48 81 EC 10 01 00 00 48 8B F9 48 8B DA 48 8B 0D ?? ?? ?? ?? "
			"48 85 C9 0F 84 ?? ?? ?? ?? 48 8B 01 8B 52 3C FF 90 A8 00 00 00 84 C0")
		// Damage_NoPhysicsForce a slot later: CGameRules' destructor takes two
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 53 48 89 FB 48 81 EC ?? ?? ?? ?? 4C 8D 2D ?? ?? ?? ?? 49 8B 7D 00 "
			"48 85 FF 0F 84 ?? ?? ?? ?? 48 8B 07 49 89 F4 8B 76 3C FF 90 B0 00 00 00 84 C0");
}
