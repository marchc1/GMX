#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// A map's pakfile lump: a zip of the files the map ships (its own materials, models and cubemaps), stored or LZMA
// compressed (ZIP method 14) as vbsp and bspzip write them

namespace gmx::world
{
	struct PakfileEntry
	{
		/// Lowercase, with forward slashes
		std::string name;
		std::vector<std::uint8_t> data;
	};

	struct Pakfile
	{
		std::vector<PakfileEntry> entries;
		/// Names that would leave the folder they're unpacked into. Left out
		int unsafe = 0;
	};

	std::expected<Pakfile, std::string> ReadPakfile(std::span<const std::uint8_t> zip);

	/// Unpacks the map's pakfile into a folder in cache named after the map and the pakfile's contents, unless it's
	/// there already, and removes the map's folders from other pakfiles. A folder that's there is whole
	std::expected<std::filesystem::path, std::string> UnpackPakfile(std::string_view map, std::span<const std::uint8_t> zip,
		const std::filesystem::path& cache);
}
