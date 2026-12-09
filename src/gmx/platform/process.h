#pragma once

#include <filesystem>
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace gmx::platform
{
	void WriteDebugOutput(std::string_view text);

	[[noreturn]] void TerminateCurrentProcess(int exitCode);

	/// Path of the binary GMX is linked into (ghostinj.dll, gmx.dll, or a test exe)
	std::filesystem::path ThisModulePath();

	/// Whether the process was started with this option, like "-gmx_trace_writes"
	bool HasLaunchOption(std::string_view option);
	/// The token after an option, like "-gmx_test_map gm_construct"
	std::optional<std::string> LaunchOptionValue(std::string_view option);

	/// srcds, as opposed to the game client
	bool IsDedicatedServer();

	/// Overwrites a loaded module's code. False if its pages can't be made writable
	bool WriteCode(void* address, std::span<const std::byte> bytes);
}
