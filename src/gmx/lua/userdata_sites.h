#pragma once

#include "gmx/patching/site.h"

// lua_shared.dll's sites for GMX's Vector and VMatrix userdata (userdata_patch.h)

namespace gmx::lua::sites
{
	// ILuaBase slots, which the symbolled Linux lua_shared_srv.so agrees with (no virtual destructor): the same on both

	/// CLuaInterface::NewUserdata's slot: PushVector is checked to call it there
	inline constexpr Value<int> NewUserdataSlot = Value<int>("ILuaBase::NewUserdata slot")
		.With(Windows64, 17)
		.With(LinuxDev64, 17);
	/// mov rcx, [rcx + state]; mov edx, edx; jmp lua_newuserdata (Linux: rdi and esi, lua_shared_srv.so 0x16650)
	inline constexpr Site NewUserdata = Site("CLuaInterface::NewUserdata")
		.WithSignature(Windows64, "48 8B 49 {state:u8} 8B D2 E9")
		.WithSignature(LinuxDev64, "48 8B 7F {state:u8} 89 F6 E9");

	/// NewUserdata(size) through the vtable, then the Vector written in.
	/// GCC's (lua_shared_srv.so 0x176e0, PushAngle the same at 0x177c0) first compares the vtable's slot with
	/// CLuaInterface::NewUserdata ({inlined}) and, while it's still that, calls lua_newuserdata itself: a detour on
	/// NewUserdata alone doesn't see those Vectors
	inline constexpr Site PushVector = Site("CLuaInterface::PushVector")
		.InVTable("CLuaInterface")
		.WithSlot(Windows64, 49)
		.WithSlot(LinuxDev64, 49)
		.WithSignature(Windows64, "48 89 5C 24 08 57 48 83 EC 20 48 8B 01 48 8B DA BA {size:u32} 48 8B F9 FF 90 {slot:i32}")
		.WithSignature(LinuxDev64,
			"55 48 8D 15 {inlined:rel32} 48 89 E5 41 54 49 89 F4 53 48 8B 07 48 89 FB 48 8B 80 {slot:i32} 48 39 D0 "
			"0F 85 ?? ?? ?? ?? 48 8B 7F ?? BE {size:u32} E8");
}
