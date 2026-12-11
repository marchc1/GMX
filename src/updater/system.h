#pragma once

#include "update/update_files.h"

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

// What the updater needs from the system it runs on

namespace gmx::updater
{
	/// Before anything else, with main's arguments
	void Initialize(int argc, char** argv);
	/// The command line, UTF-8, without the program
	std::vector<std::string> Arguments();
	std::filesystem::path RunningExe();
	/// An environment variable, UTF-8
	std::optional<std::string> Environment(const char* name);

	/// Whether a window can be shown: always on Windows, with an X display that opens on Linux
	bool CanShowWindow();
	/// Text goes to the terminal it was started from, if any
	void UseConsole();

	/// False if it's still running after timeout
	bool WaitForExit(std::uint64_t pid, std::chrono::seconds timeout);
	std::expected<void, std::string> StartAgain(const update::Request& request);

	/// Fetches a URL into a file, following redirects. progress(got, total), total 0 when unknown
	std::expected<void, std::string> Download(const std::string& url, const std::filesystem::path& to,
		const std::function<void(std::uint64_t got, std::uint64_t total)>& progress);

	/// Where Steam itself is
	std::vector<std::filesystem::path> SteamRoots();
	/// Garry's Mod installs Steam knows of: the game's and the dedicated server's
	std::vector<std::filesystem::path> SteamGameFolders();

	/// What an install folder is, from what's in it
	std::optional<update::Kind> KindOf(const std::filesystem::path& root);
	/// The kinds this platform installs
	std::vector<update::Kind> LocalKinds();

	std::filesystem::path PathFromText(std::string_view text);
	std::string TextFromPath(const std::filesystem::path& path);
}
