#pragma once

#include "gmx/engine/map_files_sites.h"
#include "gmx/patching/site.h"

// engine.dll's sites for the level switch (level_switch_patch.h). It reads maps through IBaseFileSystem, whose slots
// are in map_files_sites.h

namespace gmx::engine::sites
{
	/// CGameServer::SpawnServer(mapName, mapFile, startSpot)
	inline constexpr Site SpawnServer = Site("CGameServer::SpawnServer")
		.WithSignature(Windows64,
			"48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 41 54 41 55 41 56 41 57 48 8D AC 24 90 FD FF FF "
			"48 81 EC 70 03 00 00 4D 8B F0 4C 8B E2 48 8B F1")
		// SpawnServer(char*, char*) there: the map's name first, as the hook reads it; the third argument is never read
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 41 56 41 55 49 89 F5 41 54 49 89 D4 53 48 89 FB 48 81 EC 58 02 00 00");

	/// CVEngineServer::GetPlayerNetInfo: sv.m_Clients[index - 1]->m_NetChannel, the index checked against the count twice.
	/// GCC reaches the clients through sv's address: server, plus countAt and clientsAt, in place of count and clients
	inline constexpr Site PlayerNetInfo = Site("CVEngineServer::GetPlayerNetInfo")
		.InVTable("CVEngineServer")
		.WithSlot(Windows64, 20)
		.WithSlot(LinuxDev64, 20)
		.WithSignature(LinuxDev64,
			"85 F6 7E ?? 48 8D 15 {server:rel32} 31 C0 3B B2 {countAt:i32} 7F ?? 48 8B 82 {clientsAt:i32} 83 EE 01 48 63 F6 "
			"48 8B 04 F0 48 8B 80 {channel:i32} C3")
		.WithSignature(Windows64,
			"48 83 EC 28 83 FA 01 7C ?? 8B 05 {count:rel32} 3B D0 7F ?? FF CA 3B D0 7C ?? 48 8D 0D ?? ?? ?? ?? FF 15 ?? ?? ?? ?? "
			"33 C0 48 8B 80 ?? ?? ?? ?? 48 83 C4 28 C3 48 8B 05 {clients:rel32} 48 8B 04 D0 48 8B 80 {channel:i32} 48 83 C4 28 C3");

	/// CVEngineServer::ClientCommand, past its formatting: a NET_StringCmd on the stack, to the client's SendNetMsg.
	/// GCC's stringCmd is the vtable symbol: the vtable the object points at is stringCmdVTableAt into it
	inline constexpr Site ClientCommand = Site("CVEngineServer::ClientCommand")
		.InVTable("CVEngineServer")
		.WithSlot(Windows64, 38)
		.WithSlot(LinuxDev64, 38)
		.WithSignature(LinuxDev64,
			"48 8D 05 {server:rel32} 85 D2 7E ?? 3B 90 {countAt:i32} 7E ?? 8B 88 ?? ?? ?? ?? 4C 89 E6 31 C0 48 8D 3D ?? ?? ?? ?? "
			"E8 ?? ?? ?? ?? 48 81 C4 ?? ?? ?? ?? 5B 41 5C 5D C3 66 0F 1F 44 00 00 48 8D 0D {stringCmd:rel32} 83 EA 01 "
			"C6 85 ?? ?? ?? ?? 01 48 8B 80 {clientsAt:i32} 48 63 D2 48 C7 85 ?? ?? ?? ?? 00 00 00 00 4C 89 A5 ?? ?? ?? ?? "
			"48 83 C1 {stringCmdVTableAt:i8} 48 89 8D ?? ?? ?? ?? 48 8B 04 D0 48 85 C0 74 ?? 48 8D 78 {interface:i8} 48 8B 40 ?? "
			"31 D2 48 8D B5 ?? ?? ?? ?? FF 90 {sendNetMsg:i32}",
			0xAC)
		.WithSignature(Windows64,
			"48 8B CB E8 ?? ?? ?? ?? 83 F8 01 7C ?? 8B 0D {count:rel32} 3B C1 7F ?? 33 DB C6 44 24 28 01 FF C8 48 89 5C 24 30 "
			"48 89 7C 24 40 48 8D 15 {stringCmd:rel32} 48 89 54 24 20 3B C1 7C ?? 48 8D 0D ?? ?? ?? ?? FF 15 ?? ?? ?? ?? EB ?? "
			"8B C8 48 8B 05 {clients:rel32} 48 8B 14 C8 48 85 D2 48 8D 42 {interface:i8} 48 0F 44 C3 48 8B D8 48 8B 03 48 8D 54 24 20 "
			"45 33 C0 48 8B CB FF 90 {sendNetMsg:i32}",
			0x52);

	/// INetChannelInfo::IsLoopback
	inline constexpr Value<int> IsLoopbackSlot = Value<int>("INetChannelInfo::IsLoopback slot").With(Windows64, 6).With(LinuxDev64, 6);
}
