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
		constexpr int TexinfoLump = 6;
		constexpr int ModelsLump = 14;
		constexpr int BrushesLump = 18;
		constexpr int BrushSidesLump = 19;
		/// dmodel_t: mins, maxs, origin, headnode, firstface, numfaces
		constexpr std::size_t ModelSize = 48;
		/// dbrush_t: first side, side count, contents
		constexpr std::size_t BrushSize = 12;
		/// dbrushside_t: plane, texinfo, displacement, bevel, thin
		constexpr std::size_t BrushSideSize = 8;
		constexpr std::size_t BrushSideTexinfo = 2;
		/// texinfo_t: two texture vecs, two lightmap vecs, flags, texdata
		constexpr std::size_t TexinfoSize = 72;
		constexpr std::size_t TexinfoFlags = 64;
		constexpr std::int32_t SurfSky2d = 0x2;
		constexpr std::int32_t SurfSky = 0x4;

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

		std::expected<void, std::string> CheckStock(std::span<const std::uint8_t> header)
		{
			if (header.size() < HeaderSize || At<std::uint32_t>(header, 0) != Ident)
				return std::unexpected("not a BSP");
			auto version = At<std::int32_t>(header, 4);
			if (version < 19 || version > 21)
				return std::unexpected(std::format("BSP version {:#x} isn't a stock one (19 to 21)", static_cast<std::uint32_t>(version)));
			return {};
		}

		std::expected<Lump, std::string> LumpOf(std::span<const std::uint8_t> header, int index, std::size_t recordSize,
			const char* what)
		{
			auto lump = At<Lump>(header, 8 + index * sizeof(Lump));
			if (lump.fourCC != 0)
				return std::unexpected(std::format("its {} lump is compressed", what));
			if (lump.offset < 0 || lump.length < 0 || lump.length % recordSize != 0)
				return std::unexpected(std::format("its {} lump isn't whole records", what));
			return lump;
		}

		class BspFile
		{
		public:
			explicit BspFile(const std::filesystem::path& file) : in_(file, std::ios::binary), name_(file.string()) {}

			std::expected<std::vector<std::uint8_t>, std::string> Header()
			{
				if (!in_)
					return std::unexpected(std::format("can't open {}", name_));
				auto header = Read(0, HeaderSize);
				if (!header)
					return std::unexpected("not a BSP");
				if (auto stock = CheckStock(*header); !stock)
					return std::unexpected(stock.error());
				return header;
			}

			std::expected<std::vector<std::uint8_t>, std::string> Read(std::int64_t offset, std::size_t size)
			{
				std::vector<std::uint8_t> bytes(size);
				in_.clear();
				in_.seekg(offset);
				in_.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
				if (in_.gcount() != static_cast<std::streamsize>(size))
					return std::unexpected(std::format("{} is cut short", name_));
				return bytes;
			}

		private:
			std::ifstream in_;
			std::string name_;
		};
	}

	std::expected<partition::Bounds, std::string> StockMapBounds(std::span<const std::uint8_t> header,
		std::span<const std::uint8_t> firstModel)
	{
		if (auto stock = CheckStock(header); !stock)
			return std::unexpected(stock.error());
		auto lump = At<Lump>(header, 8 + ModelsLump * sizeof(Lump));
		if (lump.fourCC != 0)
			return std::unexpected("its model lump is compressed");
		if (lump.offset < 0 || lump.length < static_cast<std::int32_t>(ModelSize) || firstModel.size() < ModelSize)
			return std::unexpected("it has no world model");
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
		BspFile bsp(file);
		auto header = bsp.Header();
		if (!header)
			return std::unexpected(header.error());
		auto lump = At<Lump>(*header, 8 + ModelsLump * sizeof(Lump));
		if (lump.offset < 0 || lump.length < static_cast<std::int32_t>(ModelSize))
			return std::unexpected("it has no world model");
		auto model = bsp.Read(lump.offset, ModelSize);
		if (!model)
			return std::unexpected(model.error());
		return StockMapBounds(*header, *model);
	}

	std::expected<StockMapSky, std::string> StockMapSkyOf(const std::filesystem::path& file)
	{
		BspFile bsp(file);
		auto header = bsp.Header();
		if (!header)
			return std::unexpected(header.error());
		auto brushesLump = LumpOf(*header, BrushesLump, BrushSize, "brush");
		auto sidesLump = LumpOf(*header, BrushSidesLump, BrushSideSize, "brush side");
		auto texinfoLump = LumpOf(*header, TexinfoLump, TexinfoSize, "texinfo");
		for (const auto* lump : {&brushesLump, &sidesLump, &texinfoLump})
		{
			if (!*lump)
				return std::unexpected(lump->error());
		}
		auto brushes = bsp.Read(brushesLump->offset, static_cast<std::size_t>(brushesLump->length));
		auto sides = bsp.Read(sidesLump->offset, static_cast<std::size_t>(sidesLump->length));
		auto texinfo = bsp.Read(texinfoLump->offset, static_cast<std::size_t>(texinfoLump->length));
		for (const auto* read : {&brushes, &sides, &texinfo})
		{
			if (!*read)
				return std::unexpected(read->error());
		}

		StockMapSky sky;
		sky.brushCount = static_cast<std::uint32_t>(brushes->size() / BrushSize);
		auto sideCount = sides->size() / BrushSideSize;
		auto texinfoCount = texinfo->size() / TexinfoSize;
		for (std::uint32_t i = 0; i < sky.brushCount; ++i)
		{
			auto first = At<std::int32_t>(*brushes, i * BrushSize);
			auto count = At<std::int32_t>(*brushes, i * BrushSize + 4);
			for (std::int32_t s = first; s < first + count; ++s)
			{
				if (s < 0 || static_cast<std::size_t>(s) >= sideCount)
					break;
				auto info = At<std::int16_t>(*sides, s * BrushSideSize + BrushSideTexinfo);
				if (info < 0 || static_cast<std::size_t>(info) >= texinfoCount)
					continue;
				if (At<std::int32_t>(*texinfo, info * TexinfoSize + TexinfoFlags) & (SurfSky | SurfSky2d))
				{
					sky.brushes.push_back(i);
					break;
				}
			}
		}
		return sky;
	}

	std::expected<std::filesystem::path, std::string> MapFolderCatalog::PathOf(std::string_view map) const
	{
		// the name comes from a map file: never a path out of the folders
		if (map.empty() || map.find_first_of("/\\:") != std::string_view::npos || map.find("..") != std::string_view::npos)
			return std::unexpected(std::format("\"{}\" isn't a map name", map));
		std::string failures;
		for (const auto& folder : folders_)
		{
			auto file = folder / (std::string(map) + ".bsp");
			std::error_code error;
			if (!std::filesystem::exists(file, error))
				continue;
			auto bounds = StockMapBoundsOf(file);
			if (bounds)
				return file;
			failures += std::format("{}{}: {}", failures.empty() ? "" : "; ", file.string(), bounds.error());
		}
		if (!failures.empty())
			return std::unexpected(failures);
		return std::unexpected("not in any maps folder");
	}

	std::expected<partition::Bounds, std::string> MapFolderCatalog::BoundsOf(std::string_view map) const
	{
		{
			std::scoped_lock lock(mutex_);
			if (auto found = found_.find(map); found != found_.end())
				return found->second;
		}
		auto path = PathOf(map);
		if (!path)
			return std::unexpected(path.error());
		auto bounds = StockMapBoundsOf(*path);
		if (!bounds)
			return std::unexpected(bounds.error());
		std::scoped_lock lock(mutex_);
		found_.emplace(std::string(map), *bounds);
		return bounds;
	}
}
