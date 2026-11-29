#include "gmx/world/island_catalog.h"

#include <cstring>
#include <format>
#include <fstream>

namespace gmx::world
{
	namespace
	{
		constexpr std::uint32_t Ident = 0x50534256; // "VBSP"
		constexpr std::size_t HeaderSize = 1036;
		constexpr int ModelsLump = 14;
		/// dmodel_t: mins, maxs, origin, headnode, firstface, numfaces
		constexpr std::size_t ModelSize = 48;

		template <class T>
		T At(std::span<const std::uint8_t> bytes, std::size_t offset)
		{
			T value;
			std::memcpy(&value, bytes.data() + offset, sizeof(T));
			return value;
		}

		struct Lump
		{
			std::int32_t offset;
			std::int32_t length;
			std::int32_t version;
			/// The uncompressed size when it's compressed
			std::int32_t fourCC;
		};

		std::expected<Lump, std::string> ModelsLumpOf(std::span<const std::uint8_t> header)
		{
			if (header.size() < HeaderSize || At<std::uint32_t>(header, 0) != Ident)
				return std::unexpected("not a BSP");
			auto version = At<std::int32_t>(header, 4);
			if (version < 19 || version > 21)
				return std::unexpected(std::format("BSP version {:#x} isn't a stock one (19 to 21)", static_cast<std::uint32_t>(version)));
			auto lump = At<Lump>(header, 8 + ModelsLump * sizeof(Lump));
			if (lump.fourCC != 0)
				return std::unexpected("its model lump is compressed");
			if (lump.offset < 0 || lump.length < static_cast<std::int32_t>(ModelSize))
				return std::unexpected("it has no world model");
			return lump;
		}
	}

	std::expected<partition::Bounds, std::string> StockMapBounds(std::span<const std::uint8_t> header,
		std::span<const std::uint8_t> firstModel)
	{
		auto lump = ModelsLumpOf(header);
		if (!lump)
			return std::unexpected(lump.error());
		if (firstModel.size() < ModelSize)
			return std::unexpected("its world model is cut short");
		partition::Bounds bounds;
		for (std::size_t axis = 0; axis < 3; ++axis)
		{
			bounds.min[axis] = At<float>(firstModel, axis * 4);
			bounds.max[axis] = At<float>(firstModel, 12 + axis * 4);
		}
		return bounds;
	}

	std::expected<partition::Bounds, std::string> StockMapBoundsOf(const std::filesystem::path& file)
	{
		std::ifstream in(file, std::ios::binary);
		if (!in)
			return std::unexpected(std::format("can't open {}", file.string()));
		std::vector<std::uint8_t> header(HeaderSize);
		in.read(reinterpret_cast<char*>(header.data()), static_cast<std::streamsize>(header.size()));
		if (in.gcount() != static_cast<std::streamsize>(header.size()))
			return std::unexpected("not a BSP");
		auto lump = ModelsLumpOf(header);
		if (!lump)
			return std::unexpected(lump.error());
		std::vector<std::uint8_t> model(ModelSize);
		in.seekg(lump->offset);
		in.read(reinterpret_cast<char*>(model.data()), static_cast<std::streamsize>(model.size()));
		if (in.gcount() != static_cast<std::streamsize>(model.size()))
			return std::unexpected("its world model is cut short");
		return StockMapBounds(header, model);
	}

	std::expected<partition::Bounds, std::string> MapFolderCatalog::BoundsOf(std::string_view map) const
	{
		// the name comes from a map file: never a path out of the folders
		if (map.empty() || map.find_first_of("/\\:") != std::string_view::npos || map.find("..") != std::string_view::npos)
			return std::unexpected(std::format("\"{}\" isn't a map name", map));
		std::scoped_lock lock(mutex_);
		if (auto found = found_.find(map); found != found_.end())
			return found->second;
		std::string failures;
		for (const auto& folder : folders_)
		{
			auto file = folder / (std::string(map) + ".bsp");
			std::error_code error;
			if (!std::filesystem::exists(file, error))
				continue;
			auto bounds = StockMapBoundsOf(file);
			if (bounds)
			{
				found_.emplace(std::string(map), *bounds);
				return bounds;
			}
			failures += std::format("{}{}: {}", failures.empty() ? "" : "; ", file.string(), bounds.error());
		}
		if (!failures.empty())
			return std::unexpected(failures);
		return std::unexpected("not in any maps folder");
	}
}
