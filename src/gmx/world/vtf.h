#pragma once

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

// A VTF texture's image: its first frame, face and slice, every mip level. Block compressed formats stay compressed;
// the rest become 8-bit BGRA, the order D3D9's A8R8G8B8 keeps in memory

namespace gmx::world
{
	enum class TexelFormat
	{
		Bgra8,
		Dxt1,
		Dxt3,
		Dxt5,
	};

	struct Texture
	{
		int width = 0;
		int height = 0;
		TexelFormat format = TexelFormat::Bgra8;
		/// Largest first
		std::vector<std::vector<std::uint8_t>> mips;
		/// The VTF's flags (TEXTUREFLAGS_*)
		std::uint32_t flags = 0;
	};

	std::expected<Texture, std::string> ParseVtf(std::span<const std::uint8_t> vtf);

	/// Bytes in one mip of width by height
	std::size_t MipBytes(TexelFormat format, int width, int height);
}
