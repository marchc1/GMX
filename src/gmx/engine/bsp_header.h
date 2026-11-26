#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

// A map file starts with dheader_t: ident, then version. A GMX map keeps the stock header except its version, which
// is the bytes G M X 0, and GMX's own header follows it

namespace gmx::engine
{
	inline constexpr std::uint32_t BspIdent = 0x50534256;
	inline constexpr std::uint32_t GmxBspVersion = 0x00584D47;

	enum class MapFormat
	{
		NotBsp,
		/// Any other version: whether it loads is up to the engine
		Stock,
		Gmx,
	};

	inline MapFormat MapFormatOf(std::span<const std::byte> start)
	{
		if (start.size() < 8)
			return MapFormat::NotBsp;
		std::uint32_t ident = 0;
		std::uint32_t version = 0;
		std::memcpy(&ident, start.data(), 4);
		std::memcpy(&version, start.data() + 4, 4);
		if (ident != BspIdent)
			return MapFormat::NotBsp;
		return version == GmxBspVersion ? MapFormat::Gmx : MapFormat::Stock;
	}
}
