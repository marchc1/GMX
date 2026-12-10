#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// server.dll's sites for what several patches share (server_binary.h)

namespace gmx::server::sites
{
	// Slots match the symbolled Linux server_srv.so of the same build; neither class has a virtual destructor. GCC
	// checks for CBaseEntity::GetBaseEntity and inlines it, so its patterns load the slot as `mov rax, [rax + slot]`

	/// m_iNumEnts++, `and eax, ENT_ENTRY_MASK` on the handle, then pEnt->GetBaseEntity(): slot is its byte offset
	inline constexpr Site OnAddEntity = Site("CGlobalEntityList::OnAddEntity")
		.InVTable("CGlobalEntityList")
		.WithSlot(Windows64, 0)
		.WithSignature(Windows64,
			"48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 41 8B 00 48 8B F9 FF 81 ?? ?? ?? ?? 25 FF 3F 00 00 "
			"3B 81 ?? ?? ?? ?? 7E 06 89 81 ?? ?? ?? ?? 48 8B 02 48 8B CA FF 50 {slot:u8}")
		.WithSlot(LinuxDev64, 0)
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 56 41 55 49 89 F5 41 54 49 89 FC 53 8B 02 83 87 ?? ?? ?? ?? 01 25 FF 3F 00 00 "
			"39 87 ?? ?? ?? ?? 7D 06 89 87 ?? ?? ?? ?? 49 8B 45 00 48 8D 15 ?? ?? ?? ?? 48 8B 40 {slot:u8}");

	/// pEnt->GetBaseEntity() first: slot is its byte offset
	inline constexpr Site OnRemoveEntity = Site("CGlobalEntityList::OnRemoveEntity")
		.InVTable("CGlobalEntityList")
		.WithSlot(Windows64, 1)
		.WithSignature(Windows64, "40 53 48 83 EC 20 48 8B 02 48 8B D9 48 8B CA FF 50 {slot:u8}")
		.WithSlot(LinuxDev64, 1)
		.WithSignature(LinuxDev64, "55 48 8D 15 ?? ?? ?? ?? 48 89 E5 53 48 89 FB 48 83 EC 08 48 8B 06 48 8B 40 {slot:u8} 48 39 D0");

	/// Keeps `simulating` in ebx
	inline constexpr Site GameFrame = Site("CServerGameDLL::GameFrame")
		.InVTable("CServerGameDLL")
		.WithSlot(Windows64, 6)
		.WithSignature(Windows64, "40 53 48 83 EC 40 80 3D ?? ?? ?? ?? 00 0F B6 DA")
		.WithSlot(LinuxDev64, 6)
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 41 56 41 55 41 89 F5 41 54 53 48 83 EC 18");

	/// The class list loop with CLuaClass::InitClasses inlined, up to `mov rcx, [g_Lua]`
	inline constexpr Site InitLuaClasses = Site("InitLuaClasses")
		.WithSignature(Windows64,
			"48 83 EC 28 48 8B 05 ?? ?? ?? ?? 48 85 C0 0F 84 ?? ?? ?? ?? 48 89 5C 24 30 48 89 6C 24 38 33 ED "
			"48 89 74 24 40 48 89 7C 24 48 4C 89 74 24 20 44 8B F5 39 68 10 0F 8E ?? ?? ?? ?? 0F 1F 44 00 00 "
			"48 8B 00 41 8B CE 48 8B 3C C8 48 8B 0D {lua:rel32}")
		// GCC keeps the first loop's CLuaClass::InitClasses a call
		.WithSignature(LinuxDev64,
			"48 8B 05 ?? ?? ?? ?? 48 85 C0 74 ?? 8B 50 10 85 D2 7E ?? 55 48 89 E5 53 31 DB 48 83 EC 08 66 90 48 8B 00 "
			"48 8B 3C D8 48 83 C3 01 E8 {initClasses:rel32}");

	/// Whether InitLuaClasses calls CLuaClass::InitClasses (then g_Lua and the class errors are found there) rather than
	/// having it inlined
	inline constexpr Value<bool> InitClassesCalled =
		Value<bool>("InitLuaClasses calls CLuaClass::InitClasses").With(Windows64, false).With(LinuxDev64, true);

	/// CLuaClass::InitClasses: "Double initialization of class %s?", then `lea rax, [g_Lua]`
	inline constexpr Site InitClasses = Site("CLuaClass::InitClasses")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 55 41 54 49 89 FC 53 48 83 EC 08 83 7F 1C FF 74 ?? 48 8B 77 08 48 8D 3D ?? ?? ?? ?? 31 C0 "
			"E8 ?? ?? ?? ?? 48 8D 05 {lua:rel32} 41 8B 54 24 18");

	/// How far into a function its warning string is looked for: GCC's VPhysicsUpdate uses it 0x460 in
	inline constexpr Value<std::size_t> StringReach = Value<std::size_t>("reach of a function's warning").With(Windows64, 0x400).With(LinuxDev64, 0x600);

	inline constexpr Site VPhysicsUpdate = Site("CBaseEntity::VPhysicsUpdate")
		.WithSignature(Windows64, "48 8B C4 55 48 8B EC 48 81 EC 80 00 00 00 48 89 58 10 48 8B DA 48 89 78 F0 48 8B F9")
		// switch on m_MoveType first: MOVETYPE_VPHYSICS
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 49 89 F7 41 56 41 55 41 54 53 48 89 FB 48 83 EC 48 4C 8B 25 ?? ?? ?? ?? 45 8B AC 24 ?? ?? ?? ?? "
			"45 85 ED 75 ?? 0F B6 87 ?? ?? ?? ?? 3C 06");

	/// CBaseEntity::CalcAbsolutePosition (0x1802dacd0 in 2026.09.17): returns unless m_iEFlags has EFL_DIRTY_ABSTRANSFORM
	/// (bit 11)
	inline constexpr Site CalcAbsolutePosition = Site("CBaseEntity::CalcAbsolutePosition")
		.WithSignature(Windows64, "4C 8B DC 53 48 81 EC 90 00 00 00 48 8B D9 8B 89 {flags:i32} 8B C1 C1 E8 0B A8 01 0F 84")
		.WithSignature(LinuxDev64, "8B 87 {flags:i32} F6 C4 08 75 05 C3 0F 1F 40 00 55 48 8D B7 ?? ?? ?? ?? 80 E4 F7");

	/// In it: AngleMatrix(m_angRotation, m_vecOrigin, m_rgflCoordinateFrame)
	inline constexpr Site LocalMatrix = Site("CBaseEntity::CalcAbsolutePosition's AngleMatrix")
		.WithSignature(Windows64, "48 8D B3 {angles:i32} 4D 89 73 F0 48 8B CE 4D 89 7B E8 E8 {angleMatrix:rel32}")
		.WithSignature(LinuxDev64, "48 8D BF {angles:i32} 48 83 EC 60 89 87 ?? ?? ?? ?? E8 {angleMatrix:rel32}");

	/// Then ConcatTransforms(GetParentToWorldTransform(scratch), m_rgflCoordinateFrame, tmp)
	inline constexpr Site ParentMatrix = Site("CBaseEntity::CalcAbsolutePosition's ConcatTransforms")
		.WithSignature(Windows64,
			"48 8D 54 24 50 48 8B CB E8 {parentToWorld:rel32} 48 8B C8 4C 8D 44 24 20 48 8D 93 ?? ?? ?? ?? E8 {concat:rel32}")
		.WithSignature(LinuxDev64,
			"48 8D 75 B0 48 89 DF E8 {parentToWorld:rel32} 4C 8D 75 80 4C 89 E6 48 89 C7 4C 89 F2 E8 {concat:rel32}");
}
