#pragma once

#include "gmx/client/sun_shadows.h"
#include "gmx/math/vector.h"

#include <array>
#include <cstdint>
#include <optional>

// Where the sun's shadow tiles sit. The sun never moves, so neither does what it casts: each tile is a square across the
// sun's light on a grid fixed in the world, drawn once and kept. A level is a window of tiles around the eye, each level's
// texels four times the last's. A window only moves when the eye nears its edge, and then only the tiles coming into it
// are drawn, into the atlas slots of those leaving (x and y modulo the window's tiles).
// Light space is in world units: x and y along SunBasis right and up. Depth is height: a tile holds how far below
// SunCeiling the nearest surface along each of the sun's rays is, so every tile and level shares one depth range

namespace gmx::client
{
	inline constexpr int SunLevels = 4;
	inline constexpr int SunTileTexels = 512;
	/// A window is this many tiles on a side
	inline constexpr int SunWindowTiles = 6;
	/// A level's part of the atlas. The atlas is two by two of them
	inline constexpr int SunLevelTexels = SunTileTexels * SunWindowTiles;
	inline constexpr int SunAtlasTexels = SunLevelTexels * 2;
	/// World units a texel covers, finest level first
	inline constexpr std::array<double, SunLevels> SunTexelSizes{0.75, 3.0, 12.0, 48.0};
	/// The heights shadows are cast between
	inline constexpr double SunCeiling = 65536.0;
	inline constexpr double SunFloor = -65536.0;

	struct SunBasis
	{
		math::Vector3d right;
		math::Vector3d up;
		/// The way the light goes
		math::Vector3d travel;

		static SunBasis Of(const math::Vector3d& travel);
		bool operator==(const SunBasis&) const = default;
	};

	double SunTileSize(int level);

	struct SunTile
	{
		int level = 0;
		/// On its level's grid: it covers x * size to (x + 1) * size across the light
		std::int64_t x = 0;
		std::int64_t y = 0;

		bool operator==(const SunTile&) const = default;
	};

	/// A level's window: its first tile on each axis
	struct SunWindow
	{
		std::int64_t x = 0;
		std::int64_t y = 0;

		bool operator==(const SunWindow&) const = default;
	};

	/// The window a level keeps around the eye. current stays while the eye is well inside it
	SunWindow WindowAround(const SunBasis& basis, int level, const math::Vector3d& eye, const std::optional<SunWindow>& current);

	/// Where a tile is drawn in the atlas: its first texel's column and row
	std::array<int, 2> SunTileSlot(const SunTile& tile);

	/// Points relative to frame into D3D clip space for drawing a tile's depth. Row major, for column vectors, as VMatrix
	std::array<float, 16> SunTileClip(const SunBasis& basis, const SunTile& tile, const math::Vector3d& frame);

	/// A square across the sun's light, every depth: x and y its middle, half its half side
	struct SunSquare
	{
		double x = 0.0;
		double y = 0.0;
		double half = 0.0;

		bool operator==(const SunSquare&) const = default;
	};

	SunSquare SquareOf(const SunTile& tile);
	SunSquare SquareOf(int level, const SunWindow& window);

	/// Whether a box in the world casts into a square
	bool SquareTouches(const SunBasis& basis, const SunSquare& square, const math::Vector3d& mins, const math::Vector3d& maxs);

	/// The sun's constants for the world's shaders (client/sun_shadows.h), for points relative to frame. sun is in vrad's
	/// units. Levels without a window are left out
	void FillSunConstants(float (&constants)[SunRegisters][4], const SunBasis& basis, const std::array<std::optional<SunWindow>, SunLevels>& windows,
		const math::Vector3d& frame, const math::Vector3d& sun, bool debug = false);
}
