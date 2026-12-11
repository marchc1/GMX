#pragma once

#include <expected>
#include <string>

// The updater, beside GMX's module (update/update_files.h). gmx_update hands it what to wait for and start again,
// then the game or server closes. A release's updater comes in under another name, as the one running can't be
// replaced: it's swapped in when GMX next starts

namespace gmx::update
{
	/// At GMX's start: a release's updater takes the old one's place
	void SwapInNewUpdater();

	/// Starts the updater, which waits for this process to close. The caller closes it
	std::expected<void, std::string> StartUpdater();

	/// A dedicated server quits once this tick is done, through the engine: Lua isn't let run quit
	std::expected<void, std::string> QuitServer();
}
