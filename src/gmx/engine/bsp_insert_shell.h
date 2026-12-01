#pragma once

#include "gmx/world/world.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>

// A map placed in an open world drops the sky brushes that seal it: they're only there because vbsp needs a sealed
// map. A stock map placed as a BSP-insert drops its 3D skybox too, which isn't drawn. In the engine's collision data (the
// CM's brushes and leaves) they become empty, so traces and point contents pass through them onto the world's ground.
// So does the space outside the sealed map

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

	/// One map's collision arrays
	struct ShellArrays
	{
		std::byte* leafs = nullptr;
		std::uint32_t leafCount = 0;
		const std::uint16_t* leafBrushes = nullptr;
		std::byte* brushes = nullptr;
		std::uint32_t brushCount = 0;
	};

	struct ShellOpened
	{
		std::size_t brushes = 0;
		int leaves = 0;
	};

	/// Empties the sky brushes and the 3D skybox's, and gives the leaves that held them their other brushes' contents.
	/// Empties the leaves outside the sealed map too (solid, with no brushes): CM_UnsweptBoxTrace finds a box all solid
	/// when every leaf it touches is, and point contents read the leaf. Sky brushes have to be solid, the skybox's can
	/// be anything
	std::expected<ShellOpened, std::string> OpenShell(const ShellArrays& arrays, std::span<const std::uint32_t> skyBrushes,
		std::span<const std::uint32_t> skyboxBrushes = {});

	/// Opens the shell of the map the world belongs to, once per loaded map
	void OpenBspInsertShell(const world::World& world);
}
