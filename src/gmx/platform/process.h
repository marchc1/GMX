#pragma once

#include <filesystem>
#include <string_view>

namespace gmx::platform
{
	void WriteDebugOutput(std::string_view text);

	[[noreturn]] void TerminateCurrentProcess(int exitCode);

	/// Path of the binary GMX is linked into (ghostinj.dll, launcher.dll, or a test exe)
	std::filesystem::path ThisModulePath();

	/// Whether the process was started with this option, like "-gmx_trace_writes"
	bool HasLaunchOption(std::string_view option);

	/// srcds, as opposed to the game client
	bool IsDedicatedServer();
}
