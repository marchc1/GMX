#pragma once

#include "gmx/patching/site.h"

#include <string_view>

// engine.dll's and server.dll's sites for the server scope patches (server_scopes_patch.h)

namespace gmx::server::sites
{
	/// engine.dll, in _Host_RunFrame_Server: `movzx ecx, finalTick`, the frame's start time stored, then `call SV_Frame`.
	/// Searched for after each place that names the function, the first match taken, so it's a pattern rather than a Site
	inline constexpr Value<std::string_view> ServerFrameCallPattern = Value<std::string_view>("_Host_RunFrame_Server's SV_Frame call")
		.With(Windows64, "0F B6 ?? F2 0F 11 05 ?? ?? ?? ?? E8 {serverFrame:rel32}");

	// Slots one past the SDK's, as GameFrame's (server_binary_sites.h)

	/// Four saved registers, then three pushed: mapName, mapEntities, oldLevel, landmark, loadGame, background
	inline constexpr Site LevelInit = Site("CServerGameDLL::LevelInit")
		.InVTable("CServerGameDLL")
		.WithSlot(Windows64, 4)
		.WithSignature(Windows64, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 55 41 56 41 57 48 83 EC");

	inline constexpr Site ServerActivate = Site("CServerGameDLL::ServerActivate")
		.InVTable("CServerGameDLL")
		.WithSlot(Windows64, 5)
		.WithSignature(Windows64, "48 83 EC 28 80 3D ?? ?? ?? ?? 00 0F 85");

	/// The benchmark ended, then the level's game systems shut down
	inline constexpr Site LevelShutdown = Site("CServerGameDLL::LevelShutdown")
		.InVTable("CServerGameDLL")
		.WithSlot(Windows64, 8)
		.WithSignature(Windows64, "40 53 48 83 EC 20 48 8B 0D ?? ?? ?? ?? 48 85 C9 74 ?? BA ?? ?? ?? ?? E8");
}
