#pragma once

#include "gmx/patching/site.h"

// client.dll's and server.dll's sites for GMX's coordinate enums (coordinate_enums_patch.h)

namespace gmx::lua::sites
{
	/// CLuaEnums: the game's enums go into a new Lua state here, MAX_EDICT_BITS among them.
	/// CLuaEnums::InitLibraries(ILuaInterface*): on Linux after the two destructor slots and CLuaUser::IsUsingLua
	/// (server_srv.so 0x9e2100)
	inline constexpr Site SetEnums = Site("CLuaEnums' enum setup")
		.InVTable("CLuaEnums")
		.WithSlot(Windows64, 2)
		.WithSlot(LinuxDev64, 3)
		.WithSignature(Windows64, "48 8B C4 48 89 58 08 57 48 81 EC C0 00 00 00 0F 29 70 E8 48 8B CA")
		.WithSignature(LinuxDev64, "55 48 89 F7 48 89 E5 41 55 41 54 53 48 89 F3 48 83 EC 08 48 8B 06 FF 90 D0 01 00 00");
}
