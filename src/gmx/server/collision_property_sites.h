#pragma once

#include "gmx/patching/site.h"

#include <cstddef>
#include <string_view>

// server.dll's sites for the collision property patch (collision_property_patch.h)

namespace gmx::server::sites
{
	/// ICollideable::WorldSpaceSurroundingBounds. Its whole dirty branch: the outer entity's flags, ComputeSurroundingBox,
	/// then the relative bounds kept
	inline constexpr Site WorldSpaceSurroundingBounds = Site("CCollisionProperty::WorldSpaceSurroundingBounds")
		.InVTable("CCollisionProperty")
		.WithSlot(Windows64, 17)
		.WithSignature(Windows64,
			"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 01 49 8B F0 48 8B EA 48 8B D9 FF 50 50 "
			"48 8B 53 08 48 8B F8 8B 82 90 01 00 00 8B C8 C1 E9 0E F6 C1 01 0F 84 ?? ?? ?? ?? 0F BA F0 0E 4C 8B C6 "
			"89 82 90 01 00 00 48 8B CB 48 8B D5 E8 {computeSurroundingBox:rel32} F3 0F 10 45 00 F3 0F 5C 07 F3 0F 11 43 7C "
			"F3 0F 10 4D 04 F3 0F 5C 4F 04 F3 0F 11 8B 80 00 00 00 F3 0F 10 45 08 F3 0F 5C 47 08 F3 0F 11 83 84 00 00 00 "
			"F3 0F 10 0E F3 0F 5C 0F F3 0F 11 8B 88 00 00 00")
		// GCC inlines GetCollisionOrigin (GetAbsOrigin) and the clean branch first: the relative bounds added to it
		.WithSlot(LinuxDev64, 17)
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 56 49 89 D6 41 55 48 8D 15 ?? ?? ?? ?? 49 89 F5 41 54 53 48 8B 07 48 89 FB 48 8B 40 50 "
			"48 39 D0 0F 85 ?? ?? ?? ?? 4C 8B 67 08 41 8B 84 24 ?? ?? ?? ?? 4C 89 E2 F6 C4 08 0F 85 ?? ?? ?? ?? "
			"49 81 C4 ?? ?? ?? ?? F6 C4 40 0F 85 ?? ?? ?? ?? F3 0F 10 43 7C F3 41 0F 58 04 24 F3 41 0F 11 45 00 "
			"F3 0F 10 83 80 00 00 00 F3 41 0F 58 44 24 04 F3 41 0F 11 45 04 F3 0F 10 83 84 00 00 00 "
			"F3 41 0F 58 44 24 08 F3 41 0F 11 45 08 F3 0F 10 83 88 00 00 00 F3 41 0F 58 04 24 F3 41 0F 11 06 "
			"F3 0F 10 83 8C 00 00 00 F3 41 0F 58 44 24 04 F3 41 0F 11 46 04 F3 0F 10 83 90 00 00 00 "
			"F3 41 0F 58 44 24 08 F3 41 0F 11 46 08 5B 41 5C 41 5D 41 5E 5D C3 0F 1F 40 00 80 E4 BF 4C 89 EE "
			"48 89 DF 89 82 ?? ?? ?? ?? 4C 89 F2 E8 {computeSurroundingBox:rel32}");

	/// ComputeSurroundingBox: SOLID_CUSTOM, then the surround type
	inline constexpr Site ComputeSurroundingBox = Site("CCollisionProperty::ComputeSurroundingBox")
		.WithSignature(Windows64,
			"48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 01 49 8B F0 48 8B FA 48 8B D9 FF 50 68 83 F8 05 75 ?? "
			"80 7B 48 04")
		// GetSolid checked for CCollisionProperty's own and inlined
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 4C 8D 35 ?? ?? ?? ?? 41 55 49 89 D5 41 54 49 89 F4 53 48 89 FB 48 83 EC 08 "
			"48 8B 07 48 8B 40 68 4C 39 F0 0F 85 ?? ?? ?? ?? 0F B6 47 49 83 F8 05 0F B6 53 48");

	/// CBaseAnimating::GetBoneCache up to Studio_GetBoneCache(m_boneCacheHandle)
	inline constexpr Site GetBoneCache = Site("CBaseAnimating::GetBoneCache")
		.WithSignature(Windows64,
			"48 89 5C 24 18 41 56 B8 40 30 00 00 E8 ?? ?? ?? ?? 48 2B E0 80 B9 0D 04 00 00 00 48 8B D9 0F 85 ?? ?? ?? ?? "
			"48 83 B9 F8 16 00 00 00 75 12 E8 ?? ?? ?? ?? 48 85 C0 74 08 48 8B CB E8 ?? ?? ?? ?? 4C 8B B3 F8 16 00 00 "
			"4D 85 F6 0F 84 ?? ?? ?? ?? 48 8B 8B 28 16 00 00 48 89 B4 24 50 30 00 00 48 89 BC 24 58 30 00 00 E8 "
			"{studioGetBoneCache:rel32}")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 53 48 89 FB 48 81 EC ?? ?? ?? ?? 80 BF ?? ?? ?? ?? 00 0F 85 ?? ?? ?? ?? "
			"4C 8B B7 ?? ?? ?? ?? 4D 85 F6 0F 84 ?? ?? ?? ?? 48 8B BB 78 16 00 00 E8 {studioGetBoneCache:rel32}");
	/// ...which TestHitboxes calls once the hitbox set is there
	inline constexpr Site GetBoneCacheCall = Site("CBaseAnimating::TestHitboxes's GetBoneCache call")
		.WithSignature(Windows64, "83 78 04 00 0F 84 ?? ?? ?? ?? 48 8B CB E8 {getBoneCache:rel32}")
		// GCC branches to the call once the hitbox set has hitboxes
		.WithSignature(LinuxDev64, "4C 89 EF E8 {getBoneCache:rel32} 48 85 C0 48 89 C7 74");

	/// CBaseEntity::TestHitboxes's slot
	inline constexpr Value<int> TestHitboxesSlot = Value<int>("CBaseEntity::TestHitboxes slot").With(Windows64, 14).With(LinuxDev64, 15);

	// ICollideable::GetSolid, GetSolidFlags
	inline constexpr Value<int> GetSolidSlot = Value<int>("ICollideable::GetSolid slot").With(Windows64, 13).With(LinuxDev64, 13);
	inline constexpr Value<int> GetSolidFlagsSlot = Value<int>("ICollideable::GetSolidFlags slot").With(Windows64, 14).With(LinuxDev64, 14);

	// CCollisionProperty
	inline constexpr Value<std::ptrdiff_t> CollisionOuter = Value<std::ptrdiff_t>("CCollisionProperty::m_pOuter").With(Windows64, 0x8).With(LinuxDev64, 0x8);
	inline constexpr Value<std::ptrdiff_t> SurroundType =
		Value<std::ptrdiff_t>("CCollisionProperty::m_nSurroundType").With(Windows64, 0x48).With(LinuxDev64, 0x48);
	inline constexpr Value<std::ptrdiff_t> SurroundingMins =
		Value<std::ptrdiff_t>("CCollisionProperty::m_vecSurroundingMins").With(Windows64, 0x7C).With(LinuxDev64, 0x7C);
	inline constexpr Value<std::ptrdiff_t> SurroundingMaxs =
		Value<std::ptrdiff_t>("CCollisionProperty::m_vecSurroundingMaxs").With(Windows64, 0x88).With(LinuxDev64, 0x88);

	/// The class CBaseEntity's m_Collision really is, as RTTI names a nested class
	inline constexpr Value<std::string_view> NetworkedCollisionClass = Value<std::string_view>("CBaseEntity's m_Collision class")
		.With(Windows64, "NetworkVar_m_Collision@CBaseEntity")
		.With(LinuxDev64, "CBaseEntity::NetworkVar_m_Collision");

	/// CBaseAnimating::m_boneCacheHandle
	inline constexpr Value<std::ptrdiff_t> BoneCacheHandle =
		Value<std::ptrdiff_t>("CBaseAnimating::m_boneCacheHandle").With(Windows64, 0x1628).With(LinuxDev64, 0x1678);
}
