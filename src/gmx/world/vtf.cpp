#include "gmx/world/vtf.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <optional>

namespace gmx::world
{
	namespace
	{
		// VTFFileHeader_t
		/// major, then minor
		constexpr std::size_t Version = 4;
		constexpr std::size_t HeaderSize = 12;
		constexpr std::size_t Width = 16;
		constexpr std::size_t Height = 18;
		constexpr std::size_t Flags = 20;
		constexpr std::size_t Frames = 24;
		constexpr std::size_t Format = 52;
		constexpr std::size_t MipCount = 56;
		constexpr std::size_t LowFormat = 57;
		constexpr std::size_t LowWidth = 61;
		constexpr std::size_t LowHeight = 62;
		constexpr std::size_t Depth = 63;
		constexpr std::size_t ResourceCount = 68;
		constexpr std::size_t Resources = 80;
		constexpr std::uint32_t HighResResource = 0x30;
		constexpr std::uint32_t EnvironmentMap = 0x4000;

		/// IMAGE_FORMAT_*: how many bytes a texel, and where its B, G, R and A are (-1 for none, 255 for full)
		struct Layout
		{
			int bytes;
			int b, g, r, a;
		};

		std::optional<Layout> LayoutOf(std::int32_t format)
		{
			switch (format)
			{
			case 0: return Layout{4, 2, 1, 0, 3};  // RGBA8888
			case 1: return Layout{4, 1, 2, 3, 0};  // ABGR8888
			case 2: return Layout{3, 2, 1, 0, -1}; // RGB888
			case 3: return Layout{3, 0, 1, 2, -1}; // BGR888
			case 5: return Layout{1, 0, 0, 0, -1}; // I8
			case 6: return Layout{2, 0, 0, 0, 1};  // IA88
			case 8: return Layout{1, -1, -1, -1, 0}; // A8
			case 11: return Layout{4, 3, 2, 1, 0}; // ARGB8888
			case 12: return Layout{4, 0, 1, 2, 3}; // BGRA8888
			case 16: return Layout{4, 0, 1, 2, -1}; // BGRX8888
			default: return std::nullopt;
			}
		}

		template <class T>
		T At(std::span<const std::uint8_t> bytes, std::size_t offset)
		{
			T value{};
			if (offset + sizeof(T) <= bytes.size())
				std::memcpy(&value, bytes.data() + offset, sizeof(T));
			return value;
		}
	}

	std::size_t MipBytes(TexelFormat format, int width, int height)
	{
		auto blocks = static_cast<std::size_t>(std::max(1, (width + 3) / 4)) * static_cast<std::size_t>(std::max(1, (height + 3) / 4));
		switch (format)
		{
		case TexelFormat::Dxt1: return blocks * 8;
		case TexelFormat::Dxt3:
		case TexelFormat::Dxt5: return blocks * 16;
		case TexelFormat::Bgra8: break;
		}
		return static_cast<std::size_t>(std::max(1, width)) * static_cast<std::size_t>(std::max(1, height)) * 4;
	}

	std::expected<Texture, std::string> ParseVtf(std::span<const std::uint8_t> vtf)
	{
		if (vtf.size() < 64 || std::memcmp(vtf.data(), "VTF", 4) != 0)
			return std::unexpected("not a VTF");
		auto minor = At<std::uint32_t>(vtf, Version + 4);
		auto headerSize = At<std::uint32_t>(vtf, HeaderSize);
		Texture out;
		out.width = At<std::uint16_t>(vtf, Width);
		out.height = At<std::uint16_t>(vtf, Height);
		out.flags = At<std::uint32_t>(vtf, Flags);
		int frames = std::max<int>(1, At<std::uint16_t>(vtf, Frames));
		auto format = At<std::int32_t>(vtf, Format);
		int mips = std::max<int>(1, At<std::uint8_t>(vtf, MipCount));
		auto lowFormat = At<std::int32_t>(vtf, LowFormat);
		int lowWidth = At<std::uint8_t>(vtf, LowWidth);
		int lowHeight = At<std::uint8_t>(vtf, LowHeight);
		int depth = minor >= 2 ? std::max<int>(1, At<std::uint16_t>(vtf, Depth)) : 1;
		int faces = (out.flags & EnvironmentMap) ? (minor < 5 ? 7 : 6) : 1;

		std::optional<Layout> layout;
		std::size_t texelBytes = 0;
		switch (format)
		{
		case 13: out.format = TexelFormat::Dxt1; break;
		case 14: out.format = TexelFormat::Dxt3; break;
		case 15: out.format = TexelFormat::Dxt5; break;
		default:
			layout = LayoutOf(format);
			if (!layout)
				return std::unexpected(std::format("image format {} isn't read", format));
			out.format = TexelFormat::Bgra8;
			texelBytes = static_cast<std::size_t>(layout->bytes);
			break;
		}
		auto storedBytes = [&](int level) {
			int w = std::max(1, out.width >> level);
			int h = std::max(1, out.height >> level);
			if (layout)
				return static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * texelBytes;
			return MipBytes(out.format, w, h);
		};

		std::size_t start = headerSize;
		if (minor >= 3)
		{
			// only as many as the file has room for
			auto resources = std::min<std::size_t>(At<std::uint32_t>(vtf, ResourceCount), vtf.size() > Resources ? (vtf.size() - Resources) / 8 : 0);
			for (std::size_t r = 0; r < resources; ++r)
			{
				auto entry = Resources + static_cast<std::size_t>(r) * 8;
				if ((At<std::uint32_t>(vtf, entry) & 0xffffff) == HighResResource)
					start = At<std::uint32_t>(vtf, entry + 4);
			}
		}
		else if (lowFormat == 13 && lowWidth > 0 && lowHeight > 0)
			start += MipBytes(TexelFormat::Dxt1, lowWidth, lowHeight);

		// smallest mip first; in each, every frame, face and slice
		std::vector<std::vector<std::uint8_t>> smallestFirst;
		auto at = start;
		for (int level = mips - 1; level >= 0; --level)
		{
			auto size = storedBytes(level);
			if (at > vtf.size() || size > vtf.size() - at)
				return std::unexpected(std::format("the VTF ends inside mip {}", level));
			std::vector<std::uint8_t> image(vtf.begin() + static_cast<std::ptrdiff_t>(at), vtf.begin() + static_cast<std::ptrdiff_t>(at + size));
			if (layout)
			{
				std::vector<std::uint8_t> bgra(image.size() / texelBytes * 4);
				for (std::size_t t = 0, n = image.size() / texelBytes; t < n; ++t)
				{
					const auto* in = image.data() + t * texelBytes;
					auto channel = [&](int at, std::uint8_t none) { return at < 0 ? none : in[at]; };
					bgra[t * 4 + 0] = channel(layout->b, 0);
					bgra[t * 4 + 1] = channel(layout->g, 0);
					bgra[t * 4 + 2] = channel(layout->r, 0);
					bgra[t * 4 + 3] = channel(layout->a, 255);
				}
				image = std::move(bgra);
			}
			smallestFirst.push_back(std::move(image));
			// past the end, the next mip fails
			auto copies = static_cast<std::size_t>(frames) * static_cast<std::size_t>(faces) * static_cast<std::size_t>(depth);
			at = size && copies > (vtf.size() - at) / size ? vtf.size() + 1 : at + size * copies;
		}
		for (auto it = smallestFirst.rbegin(); it != smallestFirst.rend(); ++it)
			out.mips.push_back(std::move(*it));
		return out;
	}
}
