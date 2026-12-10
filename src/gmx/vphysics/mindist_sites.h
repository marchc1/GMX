#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// vphysics.dll's sites for the far contacts patch (mindist_patch.h)

namespace gmx::vphysics::sites
{
	/// Both recalcs up to their difference: side 0's object, its environment's time code, the recalc stamp...
	/// ...then a step budget of 0, and both sides' features
	inline constexpr Site MindistRecalc = Site("IVP_Mindist recalc")
		.WithSignature(Windows64,
			"40 57 48 81 EC 70 08 00 00 48 8B 41 48 48 8B F9 48 8B 50 30 8B 82 A0 01 00 00 39 81 C0 00 00 00 75 0E "
			"B8 04 00 00 00 48 81 C4 70 08 00 00 5F C3 48 89 AC 24 88 08 00 00 4C 8B C7 48 89 B4 24 90 08 00 00 33 ED "
			"4C 89 B4 24 68 08 00 00 4C 89 BC 24 60 08 00 00 4C 8D 3D ?? ?? ?? ?? 48 89 9C 24 80 08 00 00 89 81 C0 00 00 00 "
			"48 89 7C 24 20 89 AC 24 50 08 00 00 "
			"89 6C 24 28 66 0F 1F 44 00 00 49 8B 40 50 0F 18 10 49 8B 80 88 00 00 00 0F 18 10")
		// Linux: IVP_Mindist::recalc_invalid_mindist
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 53 48 81 EC 58 08 00 00 48 8B 47 48 48 8B 40 30 8B 80 A8 01 00 00 39 87 C0 00 00 00 "
			"0F 84 ?? ?? ?? ?? 49 89 FF 89 87 C0 00 00 00 48 89 F9 48 89 BD 90 F7 FF FF 4C 8D A5 90 F7 FF FF C7 45 C0 00 00 00 00 "
			"48 8D 1D ?? ?? ?? ?? C7 85 98 F7 FF FF 00 00 00 00");
	/// ...the same start, then a step budget of 20
	inline constexpr Site MindistRecalcExact = Site("IVP_Mindist exact recalc")
		.WithSignature(Windows64,
			"40 57 48 81 EC 70 08 00 00 48 8B 41 48 48 8B F9 48 8B 50 30 8B 82 A0 01 00 00 39 81 C0 00 00 00 75 0E "
			"B8 04 00 00 00 48 81 C4 70 08 00 00 5F C3 48 89 AC 24 88 08 00 00 4C 8B C7 48 89 B4 24 90 08 00 00 33 ED "
			"4C 89 B4 24 68 08 00 00 4C 89 BC 24 60 08 00 00 4C 8D 3D ?? ?? ?? ?? 48 89 9C 24 80 08 00 00 89 81 C0 00 00 00 "
			"48 89 7C 24 20 89 AC 24 50 08 00 00 "
			"C7 44 24 28 14 00 00 00 66 90 49 8B 40 50 0F 18 10 49 8B 80 88 00 00 00 0F 18 10")
		// Linux: IVP_Mindist::recalc_mindist
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 53 48 81 EC 58 08 00 00 48 8B 47 48 48 8B 40 30 8B 80 A8 01 00 00 39 87 C0 00 00 00 "
			"0F 84 ?? ?? ?? ?? 49 89 FF 89 87 C0 00 00 00 48 89 F9 48 89 BD 90 F7 FF FF 4C 8D A5 90 F7 FF FF C7 45 C0 00 00 00 00 "
			"48 8D 1D ?? ?? ?? ?? C7 85 98 F7 FF FF 14 00 00 00");

	/// IVP_Real_Object::get_cache_object: the cache, its reference count, the object's movement state, validity
	inline constexpr Site GetCacheObject = Site("IVP_Real_Object::get_cache_object")
		.WithSignature(Windows64,
			"48 89 5C 24 08 57 48 83 EC 20 48 8B 41 70 48 8B D9 48 85 C0 75 17 48 8B 49 30 48 8B D3 48 8B 89 D8 00 00 00 "
			"E8 ?? ?? ?? ?? 48 89 43 70 FF 80 C4 00 00 00 80 7B 78 08 7D 1B 48 8B 4B 70 48 8B 53 30 8B 81 C0 00 00 00 "
			"39 82 A0 01 00 00 7E 14 E8")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 53 48 89 FB 48 83 EC 08 48 8B 47 70 48 85 C0 74 ?? 83 80 C4 00 00 00 01 80 7B 78 07 48 8B 43 70 77 ?? "
			"48 8B 53 30 8B 8A A8 01 00 00 39 88 C0 00 00 00 7C");

	/// IVP_Cache_Object::update_cache_object writing the core position and the object origin: only checked, for the layout
	inline constexpr Site MindistCacheRefresh = Site("IVP_Cache_Object refresh")
		.WithSignature(Windows64,
			"F2 0F 58 99 50 01 00 00 F2 0F 11 9B A0 00 00 00 48 8D 6B 40 F2 0F 11 93 A8 00 00 00 48 8B D5 "
			"F2 0F 11 83 B0 00 00 00 48 8B CF F2 0F 11 1B F2 0F 11 53 08 F2 0F 11 43 10")
		.WithSignature(LinuxDev64, "66 0F 58 80 50 01 00 00 F2 0F 11 53 10 F2 0F 11 93 B0 00 00 00 0F 29 03 0F 29 83 A0 00 00 00");

	/// A constraint system's penetration push reading a pair's cores and their origins: only checked, for the layout
	inline constexpr Site MindistCoreOrigins = Site("IVP_Core origin")
		.WithSignature(Windows64,
			"4C 8B BA E8 00 00 00 4C 8B 2C C1 48 8D 4C 24 ?? 4D 8B B5 E8 00 00 00 F2 41 0F 10 86 F0 00 00 00 F2 41 0F 5C 87")
		.WithSignature(LinuxDev64,
			"4D 8B AC 24 E8 00 00 00 4C 8B 34 D0 49 8B 96 E8 00 00 00 F2 0F 10 82 F8 00 00 00 48 89 95 ?? ?? ?? ?? "
			"F2 41 0F 5C 85 F8 00 00 00 F2 0F 10 92 F0 00 00 00 F2 41 0F 5C 95 F0 00 00 00");

	// IVP_Mindist: its two objects, and the time code it was last recalculated at
	inline constexpr Value<std::ptrdiff_t> MindistFirstObject =
		Value<std::ptrdiff_t>("IVP_Mindist first object").With(Windows64, 0x48).With(LinuxDev64, 0x48);
	inline constexpr Value<std::ptrdiff_t> MindistSecondObject =
		Value<std::ptrdiff_t>("IVP_Mindist second object").With(Windows64, 0x80).With(LinuxDev64, 0x80);
	inline constexpr Value<std::ptrdiff_t> MindistStamp = Value<std::ptrdiff_t>("IVP_Mindist recalc time code").With(Windows64, 0xC0).With(LinuxDev64, 0xC0);
	// IVP_Environment (8 bytes further on Linux)
	inline constexpr Value<std::ptrdiff_t> IvpEnvironmentTimeCode =
		Value<std::ptrdiff_t>("IVP_Environment time code").With(Windows64, 0x1A0).With(LinuxDev64, 0x1A8);
	// IVP_Cache_Object
	inline constexpr Value<std::ptrdiff_t> CacheCorePosition =
		Value<std::ptrdiff_t>("IVP_Cache_Object core position").With(Windows64, 0x0).With(LinuxDev64, 0x0);
	inline constexpr Value<std::ptrdiff_t> CacheObjectOrigin =
		Value<std::ptrdiff_t>("IVP_Cache_Object object origin").With(Windows64, 0xA0).With(LinuxDev64, 0xA0);
	inline constexpr Value<std::ptrdiff_t> CacheReferences =
		Value<std::ptrdiff_t>("IVP_Cache_Object reference count").With(Windows64, 0xC4).With(LinuxDev64, 0xC4);
}
