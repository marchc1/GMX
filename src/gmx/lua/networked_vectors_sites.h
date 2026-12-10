#pragma once

#include "gmx/patching/site.h"

#include <string_view>

// server.dll's and client.dll's sites for NetworkedVar vectors sent as doubles (networked_vectors_patch.h). Where
// a pattern matches more than once and each match is checked by what it refers to, it's a pattern rather than a site

namespace gmx::lua::sites
{
	/// The server's sender for one var (server.dll 0x180119ED0 in 2026.12.03): checks its resend time, then
	/// UserMessageBegin(filter, "NetworkedVar") and a switch on the value's type.
	/// CLuaNetworkedVars::UpdateEntityVar(LuaNetworkedEntity_t&, LuaNetworkedVar_t&, float, CRecipientFilter&, bool)
	/// (server_srv.so 0x876920 in dev 2026.12): its prologue, keeping the filter and the force flag, then test r8b
	inline constexpr Value<std::string_view> NetworkedVarSend = Value<std::string_view>("the NetworkedVar sender")
		.With(Windows64, "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 80 7C 24 58 00 49 8B F8 48 8B F2 48 8B D9")
		.With(LinuxDev64, "55 48 89 E5 41 57 49 89 CF 41 56 49 89 F6 41 55 49 89 FD 41 54 45 89 C4 53 48 89 D3 48 83 EC 18 45 84 C0");

	/// WRITE_VEC3COORD (server.dll 0x1803755A0): g_pMsgBuffer, or Error() without one, then a jump to
	/// bf_write::WriteBitVec3Coord. MessageWriteVec3Coord(Vector const&) on Linux (server_srv.so 0xcb4430): the jump
	/// first, the Error() after it
	inline constexpr Value<std::string_view> WriteVec3Coord = Value<std::string_view>("WRITE_VEC3COORD")
		.With(Windows64, "48 83 EC 28 48 8B D1 48 8B 0D {buffer:rel32} 48 85 C9 75 0E 48 8D 0D {error:rel32}")
		.With(LinuxDev64, "48 89 FE 48 8B 3D {buffer:rel32} 48 85 FF 74 09 E9 ?? ?? ?? ?? 0F 1F 40 00 55 48 8D 3D {error:rel32}");

	/// usermessages->HookMessage("NetworkedVar", handler) (client.dll 0x18009FCE4): lea r8, handler / lea rdx, name
	inline constexpr Value<std::string_view> HookNetworkedVar = Value<std::string_view>("HookMessage(\"NetworkedVar\")")
		.With(Windows64, "4C 8D 05 {handler:rel32} 48 8D 15 {name:rel32}");

	/// The handler's switch on the type byte, Lua's type minus 1 (client.dll 0x18009F719):
	///   lea eax, [rdi-1] / cmp eax, 10 / ja / lea rdx, [image base] / cdqe / mov ecx, [rdx+rax*4+table] / add rcx, rdx / jmp rcx
	inline constexpr Site NetworkedVarSwitch = Site("the NetworkedVar handler's switch")
		.WithSignature(Windows64, "8D 47 FF 83 F8 0A 0F 87 ?? ?? ?? ?? 48 8D 15 {base:rel32} 48 98 8B 8C 82 {table:u32}");
	/// its Vector case: Vector v = {}; msg.ReadBitVec3Coord(v); push v (client.dll 0x18009F7AC)
	inline constexpr Site NetworkedVarVectorCase = Site("the NetworkedVar handler's Vector case")
		.WithSignature(Windows64,
			"48 8D 54 24 ?? 4C 89 7C 24 ?? 48 8B CE 44 89 7C 24 ?? E8 {read:rel32} 48 8D 4C 24 ?? E8 {push:rel32}");
}
