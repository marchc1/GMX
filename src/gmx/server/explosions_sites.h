#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// server.dll's sites for the far explosions patch (explosions_patch.h)

namespace gmx::server::sites
{
	/// ::RadiusDamage: g_pGameRules->RadiusDamage(info, vecSrc, flRadius, iClassIgnore, pEntityIgnore), then the blast's
	/// sound
	inline constexpr Site RadiusDamage = Site("::RadiusDamage")
		.WithSignature(Windows64,
			"48 89 5C 24 08 57 48 83 EC 50 48 8B 84 24 80 00 00 00 48 8B D9 48 8B 0D ?? ?? ?? ?? 48 8B FA 4C 8B C2 "
			"48 89 44 24 28 0F 29 74 24 40 0F 28 DA 48 8B D3 44 89 4C 24 20 4C 8B 11 0F 28 F2 41 FF 92 18 02 00 00")
		// CGameRules::RadiusDamage a slot later: its destructor takes two
		.WithSignature(LinuxDev64,
			"55 49 89 C8 89 D1 48 89 F2 48 89 E5 41 54 49 89 F4 53 48 89 FB 48 83 EC 10 48 8D 05 ?? ?? ?? ?? "
			"F3 0F 11 45 EC 48 89 DE 48 8B 38 48 8B 07 FF 90 20 02 00 00");

	/// CSoundEnt::InsertSound(SOUND_COMBAT | SOUND_CONTEXT_EXPLOSION, vecSrc, ...) at its end
	inline constexpr Site InsertSoundCall = Site("::RadiusDamage's CSoundEnt::InsertSound call")
		.WithSignature(Windows64, "B9 01 00 00 02 44 89 4C 24 28 F3 44 0F 2C C1 48 89 44 24 20 E8 {insertSound:rel32}")
		// GCC: the type in edi, and a tail call
		.WithSignature(LinuxDev64, "BF 01 00 00 02 41 5C 5D E9 {insertSound:rel32}");

	/// CBaseEntity's vtable: WorldSpaceCenter, CCollisionProperty's inlined
	inline constexpr Site WorldSpaceCenter = Site("CBaseEntity::WorldSpaceCenter")
		.InVTable("CBaseEntity")
		.WithSlot(Windows64, 0x4B8 / 8)
		.WithSignature(Windows64, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8D 99 E8 01 00 00 E8")
		// returns a const Vector& into a static ring, so the same call on both
		.WithSlot(LinuxDev64, 152)
		.WithSignature(LinuxDev64,
			"55 48 8D 87 ?? ?? ?? ?? 48 89 E5 41 57 41 56 4C 8D 3D ?? ?? ?? ?? 49 89 FE 41 55 41 54 53 48 83 EC 18 "
			"48 89 45 C8 0F B6 05");

	// CTakeDamageInfo: m_vecDamagePosition, m_vecReportedPosition, m_hInflictor
	inline constexpr Value<std::ptrdiff_t> DamagePositionOffset =
		Value<std::ptrdiff_t>("CTakeDamageInfo::m_vecDamagePosition").With(Windows64, 0x0C).With(LinuxDev64, 0x0C);
	inline constexpr Value<std::ptrdiff_t> ReportedPositionOffset =
		Value<std::ptrdiff_t>("CTakeDamageInfo::m_vecReportedPosition").With(Windows64, 0x18).With(LinuxDev64, 0x18);
	inline constexpr Value<std::ptrdiff_t> InflictorOffset = Value<std::ptrdiff_t>("CTakeDamageInfo::m_hInflictor").With(Windows64, 0x24).With(LinuxDev64, 0x24);
}
