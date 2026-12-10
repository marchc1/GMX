#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// server.dll's sites for the movement patch (movement_patch.h)

namespace gmx::server::sites
{
	/// IGameMovement: the destructor, then ProcessMovement(player, move)
	inline constexpr Site ProcessMovement = Site("CGameMovement::ProcessMovement")
		.InVTable("CGameMovement")
		.WithSlot(Windows64, 1)
		.WithSignature(Windows64,
			"48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 50 48 8B 05 ?? ?? ?? ?? 49 8B D8 0F 29 74 24 40 48 8B FA 48 8B F1")
		// the Itanium destructor's two slots first
		.WithSlot(LinuxDev64, 2)
		.WithSignature(LinuxDev64,
			"55 66 48 0F 6E DA 66 48 0F 6E C6 48 89 E5 41 57 66 0F 6C C3 41 56 49 89 FE 41 55 49 89 D5 41 54 53 48 89 F3");

	/// The Lua CMoveData:GetOrigin binding, after the NULL check's message: PushVector(&move->m_vecAbsOrigin)
	inline constexpr Site PushOrigin = Site("CMoveData:GetOrigin's PushVector")
		.WithSignature(Windows64, "48 8B 01 FF 90 F0 02 00 00 33 C0 48 83 C4 28 C3 48 8D 88 {moveOrigin:i32} E8")
		// GCC: the move data's NULL check, then PushVector; the message comes after
		.WithSignature(LinuxDev64, "48 85 C0 74 ?? 48 8D B8 {moveOrigin:i32} E8");

	/// Lua method entries: name, then the function this many bytes on
	inline constexpr Value<std::ptrdiff_t> MethodFunction = Value<std::ptrdiff_t>("Lua method entry: its function").With(Windows64, 16).With(LinuxDev64, 16);

	/// How far into CMoveData:GetOrigin its NULL message is loaded: GCC puts it at the end
	inline constexpr Value<std::size_t> NullMessageReach = Value<std::size_t>("CMoveData:GetOrigin's message reach")
		.With(Windows64, 0x60).With(LinuxDev64, 0x80);

	/// CBasePlayer::PlayStepSound(origin, surface, volume, force) on CGMOD_Player (server.dll 0x1803012E0 in 2026.12.03).
	/// CGameMovement passes it &mv->m_vecAbsOrigin
	inline constexpr Site PlayStepSound = Site("CBasePlayer::PlayStepSound")
		.InVTable("CGMOD_Player")
		.WithSlot(Windows64, 0xD40 / 8)
		.WithSignature(Windows64,
			"48 89 5C 24 20 55 56 57 48 8D AC 24 70 FF FF FF 48 81 EC 90 01 00 00 48 8B 05 ?? ?? ?? ?? 49 8B F8 "
			"0F 29 B4 24 80 01 00 00 48 8B F2 0F 28 F3 48 8B D9 83 78 1C 01")
		// CBasePlayer's, not overridden
		.WithSlot(LinuxDev64, 426)
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 89 CD 41 54 49 89 F4 53 48 89 FB 48 81 EC ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? "
			"F3 0F 11 85 ?? ?? ?? ?? 48 8B 00 83 78 1C 01");
}
