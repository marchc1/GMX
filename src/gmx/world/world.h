#pragma once

#include "gmx/partition/spatial_grid.h"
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

// A GMX map's world: its island (the BSP itself) inside the core box, and the ground its generator makes around it

namespace gmx::world
{
	inline constexpr int WorldLump = gmxbsp::WorldLump;

	struct World
	{
		std::string map;
		/// Inside it the world is the BSP's
		partition::Bounds core;
		/// Inside the core's sky walls, where the island has its own ground
		partition::Bounds interior;
		std::unique_ptr<Ground> ground;
		/// Brushes with sky on a side: the island's shell, which the open world replaces
		std::vector<std::uint32_t> skyBrushes;
		std::uint32_t brushCount = 0;
		std::uint32_t leafCount = 0;
		std::optional<SkyLight> skyLdr;
		std::optional<SkyLight> skyHdr;
	};

	std::expected<std::shared_ptr<World>, std::string> WorldOf(std::string_view mapName, const gmxbsp::Map& map);

	/// The world of the map loaded now, if it's a GMX map with one
	std::shared_ptr<const World> CurrentWorld();
	void SetCurrentWorld(std::shared_ptr<const World> world);
}
