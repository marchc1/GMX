#pragma once

#include "gmx/world/vmt.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The game's files, through its own file system's search paths: VPKs, mounted content and BSP-inserts' pakfiles

namespace gmx::client
{
	/// Lower case with forward slashes
	std::string Normalized(std::string_view name);

	/// Nullopt when it isn't there or doesn't read whole
	std::optional<std::vector<std::uint8_t>> ReadGameFile(const std::string& name);

	/// A material's keys, a patch's with what it includes. path is the file's, as "materials/x.vmt"
	std::optional<world::Vmt> LoadVmt(const std::string& path);

	/// A colour as "[r g b]", or "{r g b}" from 0 to 255
	std::optional<std::array<float, 3>> ColourOf(std::string_view value);
}
