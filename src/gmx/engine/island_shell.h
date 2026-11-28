#pragma once

#include "gmx/world/world.h"

#include <cstdint>
#include <expected>
#include <string>

// A map placed in an open world drops the sky brushes that seal it: they're only there because vbsp needs a sealed
// map. In the engine's collision data (the CM's brushes and leaves) they become empty, so traces and point contents
// pass through them onto the world's ground

namespace gmx::engine
{
	struct CollisionArrays
	{
		/// Globals holding the CM's cleaf_t (16 bytes), leaf brush index (uint16) and cbrush_t (12 bytes) arrays
		std::uintptr_t leafs = 0;
		std::uintptr_t leafBrushes = 0;
		std::uintptr_t brushes = 0;

		/// From CM_PointContents, which walks all three
		static std::expected<CollisionArrays, std::string> Locate(std::uintptr_t pointContents);
	};

	void SetCollisionArrays(const CollisionArrays& arrays);

	/// Opens the shell of the map the world belongs to, once per loaded map
	void OpenIslandShell(const world::World& world);
}
