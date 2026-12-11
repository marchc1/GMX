#pragma once

#include "update/update_files.h"

#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

// Puts a release zip in an install. Every file is written beside its place first, and only once all of them are does
// each take its place, the old one moved aside until the end: if anything fails the install is left as it was.
// What the install's manifest had and the release doesn't is deleted; anything else in the folder is left alone.
// A client's launcher.dll that isn't GMX's (a game update put the stock one back) becomes launcher_stock.dll

namespace gmx::update
{
	struct ApplyOptions
	{
		/// The install's root: the game's folder, or the dedicated server's
		std::filesystem::path root;
		/// The release zip
		std::filesystem::path zip;
		/// The kind the install is, when known
		std::optional<Kind> kind;
		/// The updater doing this: a release's copy of it is written as NewUpdaterName instead
		std::filesystem::path runningUpdater;
		std::function<void(std::string_view)> say;
	};

	/// The release's manifest, written in the install
	std::expected<Manifest, std::string> ApplyRelease(const ApplyOptions& options);

	/// Whether a launcher.dll is GMX's: it hands over to launcher_stock.dll
	bool IsGmxLauncher(const std::filesystem::path& path);

	/// The install's manifest, if it has one
	std::optional<Manifest> InstalledManifest(const std::filesystem::path& root, Kind kind);
}
