#pragma once

#include "gmx/patching/site.h"

#include <string_view>

// server.dll's sites for the player physics patch (player_physics_patch.h)

namespace gmx::server::sites
{
	/// sub_1803FA060 in 2026.09.17: sv_turbophysics, then the shadow's position
	inline constexpr Site ShadowUpdate = Site("CBasePlayer::VPhysicsShadowUpdate")
		.WithSignature(Windows64,
			"40 55 57 41 56 48 8D AC 24 50 FF FF FF 48 81 EC B0 01 00 00 48 8B 05 ?? ?? ?? ?? 4C 8B F1 4C 8B 40 78 "
			"48 8D 48 78 48 8B FA 4D 85 C0")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 49 89 F5 41 54 53 48 89 FB 48 81 EC ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? "
			"48 8B 78 38 48 8B 47 78 48 85 C0 74 ?? 80 38 00");
	/// ...and its stuck checks: UTIL_TraceEntity(..., MASK_PLAYERSOLID, ..., COLLISION_GROUP_PLAYER_MOVEMENT). There are
	/// several, so it's a pattern that has to match at least once rather than a Site
	inline constexpr Value<std::string_view> StuckTracePattern =
		Value<std::string_view>("CBasePlayer::VPhysicsShadowUpdate's stuck trace").With(Windows64, "41 B9 0B 40 01 02")
		// SysV: the mask is the fourth argument, ecx
		.With(LinuxDev64, "B9 0B 40 01 02");

	/// sub_1803F5680: if (!m_pPhysicsController) return, then GetAbsOrigin()
	inline constexpr Site PostThink = Site("CBasePlayer::PostThinkVPhysics")
		.WithSignature(Windows64,
			"48 8B C4 48 89 58 20 55 48 8D 68 98 48 81 EC 60 01 00 00 48 83 B9 ?? ?? 00 00 00 48 8B D9 0F 84")
		// GCC tests m_pPhysicsController before the prologue
		.WithSignature(LinuxDev64,
			"48 83 BF ?? ?? 00 00 00 0F 84 ?? ?? ?? ?? 55 48 89 E5 41 57 41 56 41 55 41 54 53 48 89 FB 48 81 EC ?? ?? ?? ?? "
			"F6 87 ?? ?? ?? ?? 08 0F 85");
}
