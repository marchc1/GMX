#include "gmx/world/bsp_insert_catalog.h"

#include "gmx/world/keyvalue_text.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <fstream>
#include <optional>
#include <set>

namespace gmx::world
{
	namespace
	{
		constexpr std::uint32_t Ident = 0x50534256; // "VBSP"
		constexpr std::size_t HeaderSize = 1036;
		constexpr int EntitiesLump = 0;
		constexpr int PlanesLump = 1;
		constexpr int NodesLump = 5;
		constexpr int TexinfoLump = 6;
		constexpr int LeafsLump = 10;
		constexpr int ModelsLump = 14;
		constexpr int BrushesLump = 18;
		constexpr int BrushSidesLump = 19;
		constexpr int PakfileLump = 40;
		/// dmodel_t: mins, maxs, origin, headnode, firstface, numfaces
		constexpr std::size_t ModelSize = 48;
		/// dbrush_t: first side, side count, contents
		constexpr std::size_t BrushSize = 12;
		/// dbrushside_t: plane, texinfo, displacement, bevel, thin
		constexpr std::size_t BrushSideSize = 8;
		constexpr std::size_t BrushSideTexinfo = 2;
		/// dplane_t: normal, distance, type
		constexpr std::size_t PlaneSize = 20;
		/// dnode_t: plane, children, ...
		constexpr std::size_t NodeSize = 32;
		/// dleaf_t: contents, cluster, area (9 bits) and flags, mins, maxs (shorts), ... Version 0 has an ambient light
		/// cube after them
		constexpr std::size_t LeafSize = 32;
		constexpr std::size_t LeafSizeVersion0 = 56;
		constexpr std::size_t LeafArea = 6;
		constexpr std::size_t LeafMins = 8;
		constexpr std::size_t LeafMaxs = 14;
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

		std::expected<std::vector<std::uint8_t>, std::string> ReadLump(BspFile& bsp, std::span<const std::uint8_t> header, int index,
			std::size_t recordSize, const char* what)
		{
			auto lump = LumpOf(header, index, recordSize, what);
			if (!lump)
				return std::unexpected(lump.error());
			return bsp.Read(lump->offset, static_cast<std::size_t>(lump->length));
		}

		/// Brushes touching the leaves of the sky_camera's area. A brush's bounds come from its axial sides, which vbsp
		/// gives every brush
		std::expected<std::vector<std::uint32_t>, std::string> SkyboxBrushes(BspFile& bsp, std::span<const std::uint8_t> header,
			std::span<const std::uint8_t> brushes, std::span<const std::uint8_t> sides)
		{
			auto entities = ReadLump(bsp, header, EntitiesLump, 1, "entity");
			if (!entities)
				return std::unexpected(entities.error());
			std::string text(entities->begin(), entities->end());
			if (auto end = text.find('\0'); end != std::string::npos)
				text.resize(end);
			std::optional<std::array<double, 3>> camera;
			for (const auto& entity : ParseKeyValueBlocks(text))
			{
				if (entity.Get("classname") != "sky_camera")
					continue;
				auto origin = NumbersIn(entity.Get("origin").value_or(""));
				if (origin.size() == 3)
					camera = std::array{origin[0], origin[1], origin[2]};
				break;
			}
			if (!camera)
				return std::vector<std::uint32_t>{};

			auto leafVersion = At<Lump>(header, 8 + LeafsLump * sizeof(Lump)).version;
			auto leafSize = leafVersion == 0 ? LeafSizeVersion0 : LeafSize;
			auto planes = ReadLump(bsp, header, PlanesLump, PlaneSize, "plane");
			auto nodes = ReadLump(bsp, header, NodesLump, NodeSize, "node");
			auto leafs = ReadLump(bsp, header, LeafsLump, leafSize, "leaf");
			for (const auto* read : {&planes, &nodes, &leafs})
			{
				if (!*read)
					return std::unexpected(read->error());
			}
			auto planeCount = planes->size() / PlaneSize;
			auto nodeCount = nodes->size() / NodeSize;
			auto leafCount = leafs->size() / leafSize;

			// down the world's tree, which starts at node 0
			int node = 0;
			while (node >= 0 && static_cast<std::size_t>(node) < nodeCount)
			{
				auto plane = At<std::int32_t>(*nodes, node * NodeSize);
				if (plane < 0 || static_cast<std::size_t>(plane) >= planeCount)
					return std::unexpected("its node tree has a bad plane");
				double d = -At<float>(*planes, plane * PlaneSize + 12);
				for (std::size_t axis = 0; axis < 3; ++axis)
					d += (*camera)[axis] * At<float>(*planes, plane * PlaneSize + axis * 4);
				node = At<std::int32_t>(*nodes, node * NodeSize + (d >= 0.0 ? 4 : 8));
			}
			auto leaf = static_cast<std::size_t>(-1 - node);
			if (node >= 0 || leaf >= leafCount)
				return std::unexpected("its sky_camera isn't in a leaf");
			auto areaOf = [&](std::size_t i) { return At<std::uint16_t>(*leafs, i * leafSize + LeafArea) & 0x1ff; };
			auto area = areaOf(leaf);

			// the area's empty leaves
			std::vector<std::array<double, 6>> boxes;
			for (std::size_t i = 0; i < leafCount; ++i)
			{
				if (areaOf(i) != area || At<std::int32_t>(*leafs, i * leafSize) != 0)
					continue;
				std::array<double, 6> box;
				for (std::size_t axis = 0; axis < 3; ++axis)
				{
					box[axis] = At<std::int16_t>(*leafs, i * leafSize + LeafMins + axis * 2);
					box[3 + axis] = At<std::int16_t>(*leafs, i * leafSize + LeafMaxs + axis * 2);
				}
				boxes.push_back(box);
			}

			std::vector<std::uint32_t> found;
			auto brushCount = brushes.size() / BrushSize;
			auto sideCount = sides.size() / BrushSideSize;
			for (std::uint32_t b = 0; b < brushCount; ++b)
			{
				std::array<double, 6> bounds{-1e30, -1e30, -1e30, 1e30, 1e30, 1e30};
				auto first = At<std::int32_t>(brushes, b * BrushSize);
				auto count = At<std::int32_t>(brushes, b * BrushSize + 4);
				for (std::int32_t s = first; s < first + count && s >= 0 && static_cast<std::size_t>(s) < sideCount; ++s)
				{
					auto plane = At<std::uint16_t>(sides, s * BrushSideSize);
					if (plane >= planeCount)
						continue;
					auto dist = static_cast<double>(At<float>(*planes, plane * PlaneSize + 12));
					for (std::size_t axis = 0; axis < 3; ++axis)
					{
						auto n = At<float>(*planes, plane * PlaneSize + axis * 4);
						if (n == 1.0f)
							bounds[3 + axis] = std::min(bounds[3 + axis], dist);
						else if (n == -1.0f)
							bounds[axis] = std::max(bounds[axis], -dist);
					}
				}
				bool touches = std::ranges::any_of(boxes, [&](const std::array<double, 6>& box) {
					for (std::size_t axis = 0; axis < 3; ++axis)
					{
						if (bounds[axis] > box[3 + axis] + 1.0 || bounds[3 + axis] < box[axis] - 1.0)
							return false;
					}
					return true;
				});
				if (touches)
					found.push_back(b);
			}
			return found;
		}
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

	std::expected<std::vector<std::uint8_t>, std::string> StockMapPakfileOf(const std::filesystem::path& file)
	{
		BspFile bsp(file);
		auto header = bsp.Header();
		if (!header)
			return std::unexpected(header.error());
		return ReadLump(bsp, *header, PakfileLump, 1, "pakfile");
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

		auto skybox = SkyboxBrushes(bsp, *header, *brushes, *sides);
		if (!skybox)
			return std::unexpected(skybox.error());
		sky.skybox = std::move(*skybox);
		return sky;
	}

	std::vector<std::string> MapFolderCatalog::MapNames() const
	{
		std::set<std::string> names;
		for (const auto& folder : folders_)
		{
			std::error_code error;
			for (auto it = std::filesystem::directory_iterator(folder, error); !error && it != std::filesystem::directory_iterator(); it.increment(error))
			{
				const auto& path = it->path();
				if (it->is_regular_file(error) && path.extension() == ".bsp")
					names.insert(path.stem().string());
			}
		}
		return {names.begin(), names.end()};
	}

	namespace
	{
		struct RegisteredMaps
		{
			std::mutex mutex;
			std::map<std::string, std::filesystem::path, std::less<>> files;
			std::map<std::string, std::shared_ptr<const MapAdditions>, std::less<>> additions;
		};

		RegisteredMaps& Registered()
		{
			static RegisteredMaps maps;
			return maps;
		}
	}

	void RegisterMapFile(std::string map, std::filesystem::path file, std::shared_ptr<const MapAdditions> additions)
	{
		auto& maps = Registered();
		std::scoped_lock lock(maps.mutex);
		if (additions)
			maps.additions.insert_or_assign(map, std::move(additions));
		else
			maps.additions.erase(map);
		maps.files.insert_or_assign(std::move(map), std::move(file));
	}

	std::shared_ptr<const MapAdditions> RegisteredMapAdditions(std::string_view map)
	{
		auto& maps = Registered();
		std::scoped_lock lock(maps.mutex);
		if (auto found = maps.additions.find(map); found != maps.additions.end())
			return found->second;
		return nullptr;
	}

	void ForgetMapAdditions(std::string_view map)
	{
		auto& maps = Registered();
		std::scoped_lock lock(maps.mutex);
		if (auto found = maps.additions.find(map); found != maps.additions.end())
			maps.additions.erase(found);
	}

	std::optional<std::filesystem::path> RegisteredMapFile(std::string_view map)
	{
		auto& maps = Registered();
		std::scoped_lock lock(maps.mutex);
		if (auto found = maps.files.find(map); found != maps.files.end())
			return found->second;
		return std::nullopt;
	}

	std::expected<std::filesystem::path, std::string> MapFolderCatalog::PathOf(std::string_view map) const
	{
		if (auto file = RegisteredMapFile(map))
			return *file;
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
