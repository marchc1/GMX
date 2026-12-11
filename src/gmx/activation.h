#pragma once

#include <functional>
#include <string_view>

// A server GMX hosts, dedicated or the game's own (singleplayer, listen), is GMX for a level when the level's map is a
// GMX map, or always with -gmx. Off, its server half is out of the way: the detours that follow the switch are
// unhooked and what it wrote in place is put back, so the server is stock. The switch is decided between levels
// (engine/level_switch_patch.h).
// The client half has no switch: it's always hooked, and goes by the server it's on (engine/handshake_patch.h).
// GMX loads unless the game or server is started with -nogmx

namespace gmx
{
	/// Every level a server hosts is a GMX level
	inline constexpr std::string_view GmxOption = "-gmx";
	/// GMX doesn't load
	inline constexpr std::string_view NoGmxOption = "-nogmx";

	bool GmxActive();

	/// The server half's detours follow the switch from here on. Before any patch applies
	void StartSwitch(bool on);
	/// The dedicated server dies where turning it on or off fails; the game keeps its server stock (ServerHalfAvailable)
	void SetGmxActive(bool on);

	/// The game: part of the server half didn't patch, so its own server stays stock
	void SetServerHalfUnavailable(std::string_view why);
	bool ServerHalfAvailable();

	/// For what a detour can't undo. Called right away with the current state, then on every change
	void OnGmxSwitch(std::function<void(bool on)> changed);
}
