#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What GMX's install keeps beside the updater, and what the game hands it. An install is one of three kinds, each with
// its own release zip, laid out as the install is from its root (the game's folder, or the dedicated server's).
// The manifest lists every file the release put there, so the next one can take away what it no longer has

namespace gmx::update
{
	enum class Kind
	{
		Win64Client,
		Win64Dedicated,
		Linux64Dedicated,
	};

	/// "win64-client", "win64-dedicated", "linux64-dedicated"
	std::string_view KindName(Kind kind);
	std::optional<Kind> KindNamed(std::string_view name);
	/// Where an install of that kind keeps the updater and the manifest, from its root: "bin/win64" for a client
	std::filesystem::path UpdaterDirectory(Kind kind);
	/// The release asset: "gmx-win64-client.zip"
	std::string AssetName(Kind kind);

#if defined(_WIN32)
	inline constexpr std::string_view UpdaterName = "gmx_updater.exe";
	/// A release's updater, until GMX swaps it in on its next start
	inline constexpr std::string_view NewUpdaterName = "gmx_updater.new.exe";
#else
	inline constexpr std::string_view UpdaterName = "gmx_updater";
	inline constexpr std::string_view NewUpdaterName = "gmx_updater.new";
#endif
	inline constexpr std::string_view ManifestName = "gmx_manifest.txt";
	inline constexpr std::string_view RequestName = "gmx_update_request.txt";

	struct Manifest
	{
		/// YYYYMMDDRR, 0 for a dev build's package
		std::uint32_t release = 0;
		Kind kind = Kind::Win64Client;
		/// From the install's root, with forward slashes
		std::vector<std::string> files;
	};

	std::string FormatManifest(const Manifest& manifest);
	std::expected<Manifest, std::string> ParseManifest(std::string_view text);
	/// Relative, inside the root, nothing odd in it
	bool SafePath(std::string_view path);

	/// What the game asks of the updater when it closes for an update
	struct Request
	{
		/// The process to wait for
		std::uint64_t pid = 0;
		/// Start the game again once done
		bool relaunch = false;
		std::filesystem::path exe;
		std::filesystem::path directory;
		/// The whole command line, as the system gave it
		std::string commandLine;
	};

	std::string FormatRequest(const Request& request);
	std::expected<Request, std::string> ParseRequest(std::string_view text);

	std::expected<std::string, std::string> ReadText(const std::filesystem::path& path);
	/// Written beside it, then moved over it
	std::expected<void, std::string> WriteText(const std::filesystem::path& path, std::string_view text);
}
