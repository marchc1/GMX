#pragma once

#include "gmx/partition/spatial_grid.h"
#include "gmx/world/generator_registry.h"
#include "gmx/world/ground.h"
#include "gmx/world/keyvalue_text.h"
#include "gmx/world/sky_light.h"

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "gmxbsp.h"

namespace gmxbsp
{
	struct Map;
}

// A GMX map's world: its layers' content. The map's own BSP is a stub the engine loads as the level, holding the map's
// entities; its brushwork, in the brushwork lump, is the first layer, a BSP-insert at the origin.
// The world lump holds one gmx_world block (seed, chunksize, range), then a gmx_layer block per layer (generator, name,
// reads, and the generator's settings) and a gmx_island block per placed BSP-insert

namespace gmx::world
{
	inline constexpr int WorldLump = gmxbsp::WorldLump;
	inline constexpr double DefaultChunkSize = 8192.0;
	/// The full-detail range of a map without range or fog
	inline constexpr double DefaultRange = 16384.0;
	/// How far a map is drawn without fog that hides everything past its end
	inline constexpr double DefaultFarRange = 33554432.0;

	struct Layer
	{
		/// Unique in the world. "layer<n>" (from 1) unless the block names it
		std::string name;
		/// Earlier layers whose content it sees, by index
		std::vector<std::size_t> reads;
		std::unique_ptr<Generator> generator;
	};

	struct World
	{
		std::string map;
		std::uint64_t seed = 0;
		double chunkSize = DefaultChunkSize;
		/// How far around a player chunks load at full detail: gmx_world's range, or else the map's fog end
		double range = DefaultRange;
		/// How far it's drawn at all, the coarser past range: the map's fog end if the fog hides everything past it,
		/// never less than range
		double farRange = DefaultFarRange;
		std::vector<Layer> layers;
		/// The stub's brushes with sky on a side: the walls sealing it, which the open world replaces
		std::vector<std::uint32_t> skyBrushes;
		std::uint32_t brushCount = 0;
		std::uint32_t leafCount = 0;
		std::optional<SkyLight> skyLdr;
		std::optional<SkyLight> skyHdr;
		/// Its light_environment's keys
		std::optional<SkyKeys> skyKeys;
	};

	inline constexpr int BrushworkLump = gmxbsp::BrushworkLump;

	/// What a GMX map's brushwork is known as among maps
	std::string BrushworkMapName(std::string_view map);

	/// Generators come from registry; BSP-inserts' maps are looked up in bspInserts
	std::expected<std::shared_ptr<World>, std::string> WorldOf(std::string_view mapName, const gmxbsp::Map& map,
		const BspInsertCatalog* bspInserts, const GeneratorRegistry& registry = BuiltInGenerators());

	/// The world of the map loaded now, if it's a GMX map with one
	std::shared_ptr<const World> CurrentWorld();
	void SetCurrentWorld(std::shared_ptr<const World> world);
}
