#pragma once

#include <functional>
#include <string_view>

// On the dedicated server GMX is on for a level when the server was started with -gmx, or when the level's map is a
// GMX map. Off, it's out of the way: its detours are unhooked and what it wrote in place is put back, so the server
// is stock. The switch is decided between levels (engine/level_switch_patch.h).
// The client has no switch: it's always on, and goes by the server it's on (engine/handshake_patch.h)

namespace gmx
{
	inline constexpr std::string_view GmxOption = "-gmx";

	bool GmxActive();

	/// The dedicated server's detours follow the switch from here on. Before any patch applies
	void StartSwitch(bool on);
	void SetGmxActive(bool on);

	/// For what a detour can't undo. Called right away with the current state, then on every change
	void OnGmxSwitch(std::function<void(bool on)> changed);
}
