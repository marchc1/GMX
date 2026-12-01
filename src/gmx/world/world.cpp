#include "gmx/world/world.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstring>
#include <format>
#include <span>

namespace gmx::world
{
	namespace
	{
		constexpr int BrushesLump = 18;
		constexpr std::int32_t SurfSky2d = 0x2;
		constexpr std::int32_t SurfSky = 0x4;

		/// dbrush_t
		struct MapBrush
		{
			std::int32_t firstSide;
			std::int32_t sideCount;
			std::int32_t contents;
		};

		std::string_view TextOf(const gmxbsp::Bytes& data)
		{
			std::string_view text(reinterpret_cast<const char*>(data.data()), data.size());
			auto end = text.find('\0');
			return end == std::string_view::npos ? text : text.substr(0, end);
		}

		constexpr double MaxChunkSize = 1073741824.0;

		/// Names split on spaces and commas
		std::vector<std::string_view> NamesIn(std::string_view text)
		{
			std::vector<std::string_view> names;
			std::size_t at = 0;
			while (at < text.size())
			{
				auto start = text.find_first_not_of(" ,\t", at);
				if (start == std::string_view::npos)
					break;
				auto end = text.find_first_of(" ,\t", start);
				names.push_back(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
				at = end == std::string_view::npos ? text.size() : end;
			}
			return names;
		}

		std::expected<std::vector<Layer>, std::string> LayersOf(std::span<const KeyValues> blocks, const GeneratorContext& context,
			const GeneratorRegistry& registry)
		{
			std::vector<Layer> layers;
			for (const auto& block : blocks)
			{
				auto classname = block.Get("classname").value_or("");
				std::string_view generator;
				if (classname == "gmx_layer")
					generator = block.Get("generator").value_or("");
				else if (classname == "gmx_island")
					generator = "island";
				else
					continue;

				Layer layer;
				layer.name = block.Get("name") ? std::string(*block.Get("name")) : std::format("layer{}", layers.size() + 1);
				auto where = std::format("{} \"{}\"", classname, layer.name);
				for (const auto& other : layers)
				{
					if (other.name == layer.name)
						return std::unexpected(std::format("{}: the name is taken", where));
				}
				for (auto read : NamesIn(block.Get("reads").value_or("")))
				{
					auto earlier = std::ranges::find(layers, read, &Layer::name);
					if (earlier == layers.end())
						return std::unexpected(std::format("{}: reads \"{}\", which isn't an earlier layer", where, read));
					layer.reads.push_back(static_cast<std::size_t>(earlier - layers.begin()));
				}
				auto made = registry.Make(generator, block, context);
				if (!made)
					return std::unexpected(std::format("{}: {}", where, made.error()));
				layer.generator = std::move(*made);
				layers.push_back(std::move(layer));
			}
			return layers;
		}

		std::expected<void, std::string> ReadWorldSettings(const KeyValues& block, World& world)
		{
			if (auto text = block.Get("seed"))
			{
				auto [end, error] = std::from_chars(text->data(), text->data() + text->size(), world.seed);
				if (error != std::errc{} || end != text->data() + text->size())
					return std::unexpected(std::format("gmx_world: seed \"{}\" isn't a whole number from 0 to 2^64 - 1", *text));
			}
			world.chunkSize = block.Number("chunksize").value_or(DefaultChunkSize);
			if (!(world.chunkSize >= 1.0 && world.chunkSize <= MaxChunkSize))
				return std::unexpected(std::format("gmx_world: chunksize {} isn't from 1 to 2^30", world.chunkSize));
			return {};
		}

		MapBrush BrushAt(const gmxbsp::Map& map, std::size_t index)
		{
			MapBrush brush;
			std::memcpy(&brush, map.stock[BrushesLump].data.data() + index * sizeof(MapBrush), sizeof(MapBrush));
			return brush;
		}

		std::vector<std::uint32_t> SkyBrushes(const gmxbsp::Map& map)
		{
			const auto& raw = map.stock[BrushesLump].data;
			std::vector<std::uint32_t> sky;
			for (std::size_t i = 0; i < raw.size() / sizeof(MapBrush); ++i)
			{
				auto brush = BrushAt(map, i);
				for (std::int32_t s = brush.firstSide; s < brush.firstSide + brush.sideCount; ++s)
				{
					if (s < 0 || static_cast<std::size_t>(s) >= map.brushSides.size())
						break;
					auto texinfo = map.brushSides[s].texinfo;
					if (texinfo >= 0 && static_cast<std::size_t>(texinfo) < map.texinfo.size() &&
						(map.texinfo[texinfo].flags & (SurfSky | SurfSky2d)))
					{
						sky.push_back(static_cast<std::uint32_t>(i));
						break;
					}
				}
			}
			return sky;
		}

		struct Current
		{
			std::atomic<std::shared_ptr<const World>> world;
		};

		Current& State()
		{
			static Current state;
			return state;
		}
	}

	std::expected<std::shared_ptr<World>, std::string> WorldOf(std::string_view mapName, const gmxbsp::Map& map,
		const BspInsertCatalog* bspInserts, const GeneratorRegistry& registry)
	{
		auto blocks = ParseKeyValueBlocks(TextOf(map.gmxLumps[WorldLump].data));
		auto base = std::ranges::find(blocks, std::optional<std::string_view>("gmx_world"),
			[](const KeyValues& block) { return block.Get("classname"); });
		if (base == blocks.end())
			return std::unexpected("no gmx_world in the world lump");
		// kept apart: blocks grows below
		auto settings = *base;

		auto world = std::make_shared<World>();
		world->map = std::string(mapName);
		if (auto read = ReadWorldSettings(settings, *world); !read)
			return std::unexpected(read.error());
		// the brushwork stands on the ground other layers make, so it clears none
		if (!map.gmxLumps[BrushworkLump].data.empty())
		{
			KeyValues brushwork;
			brushwork.pairs = {{"classname", "gmx_layer"}, {"generator", "island"}, {"name", "brushwork"},
				{"map", BrushworkMapName(mapName)}, {"origin", "0 0 0"}, {"clear", "0"}};
			blocks.insert(blocks.begin(), std::move(brushwork));
		}
		auto layers = LayersOf(blocks, GeneratorContext{bspInserts}, registry);
		if (!layers)
			return std::unexpected(layers.error());
		world->layers = std::move(*layers);
		for (std::size_t i = 0; i < world->layers.size(); ++i)
		{
			world->ground = world->layers[i].generator->AsGround();
			world->groundLayer = i;
			if (world->ground)
				break;
		}
		world->skyBrushes = SkyBrushes(map);
		world->brushCount = static_cast<std::uint32_t>(map.stock[BrushesLump].data.size() / sizeof(MapBrush));
		world->leafCount = static_cast<std::uint32_t>(map.leafs.size());
		auto entities = ParseKeyValueBlocks(TextOf(map.stock[0].data));
		world->skyLdr = SkyLightOf(entities, false);
		world->skyHdr = SkyLightOf(entities, true);
		world->skyKeys = SkyKeysOf(entities);
		std::optional<double> fogEnd;
		for (const auto& entity : entities)
		{
			auto end = entity.Number("fogend");
			if (entity.Get("classname") == "env_fog_controller" && end && *end > 0.0)
			{
				fogEnd = *end;
				break;
			}
		}
		if (auto range = settings.Number("range"))
		{
			if (!(*range > 0.0))
				return std::unexpected(std::format("gmx_world: range {} isn't more than 0", *range));
			world->range = *range;
		}
		else if (fogEnd)
			world->range = *fogEnd;
		world->farRange = std::max(world->range, fogEnd.value_or(DefaultFarRange));
		return world;
	}

	std::string BrushworkMapName(std::string_view map)
	{
		return std::format("{}.brushwork", map);
	}

	std::vector<partition::Bounds> GroundHoles(const World& world, const partition::Bounds& region)
	{
		ChunkRequest request;
		request.bounds = region;
		request.seed = world.seed;
		std::vector<Stamp> stamps;
		for (std::size_t i = 0; i < world.layers.size(); ++i)
		{
			if (i != world.groundLayer)
				world.layers[i].generator->StampsIn(request, stamps);
		}
		std::vector<partition::Bounds> holes;
		for (const auto& stamp : stamps)
		{
			if (stamp.kind == Stamp::Kind::Clear && partition::Overlaps(stamp.region, region))
				holes.push_back(stamp.region);
		}
		return holes;
	}

	bool GroundCleared(const World& world, const math::Vector3d& point)
	{
		for (const auto& hole : GroundHoles(world, {point, point}))
		{
			if (partition::Contains(hole, point))
				return true;
		}
		return false;
	}

	std::shared_ptr<const World> CurrentWorld()
	{
		return State().world.load();
	}

	void SetCurrentWorld(std::shared_ptr<const World> world)
	{
		State().world.store(std::move(world));
	}
}
