#include "gmx/client/sun_tiles.h"

#include <algorithm>
#include <cmath>

namespace gmx::client
{
	namespace
	{
		std::int64_t Wrapped(std::int64_t value)
		{
			auto wrapped = value % SunWindowTiles;
			return wrapped < 0 ? wrapped + SunWindowTiles : wrapped;
		}
	}

	SunBasis SunBasis::Of(const math::Vector3d& travel)
	{
		auto along = math::Normalized(travel);
		// straight down has no right of its own
		math::Vector3d side = std::abs(along.z) > 0.999 ? math::Vector3d{1.0, 0.0, 0.0} : math::Vector3d{0.0, 0.0, 1.0};
		auto right = math::Normalized(math::Cross(along, side));
		auto up = math::Cross(right, along);
		return {right, up, along};
	}

	double SunTileSize(int level)
	{
		return SunTexelSizes[static_cast<std::size_t>(level)] * SunTileTexels;
	}

	SunWindow WindowAround(const SunBasis& basis, int level, const math::Vector3d& eye, const std::optional<SunWindow>& current)
	{
		double size = SunTileSize(level);
		double x = math::Dot(eye, basis.right) / size;
		double y = math::Dot(eye, basis.up) / size;
		auto keeps = [](double at, std::int64_t first) {
			double inside = at - static_cast<double>(first);
			return inside >= 2.0 && inside <= SunWindowTiles - 2.0;
		};
		if (current && keeps(x, current->x) && keeps(y, current->y))
			return *current;
		// the eye in the middle of it
		auto first = [](double at) { return static_cast<std::int64_t>(std::floor(at - 0.5)) - (SunWindowTiles / 2 - 1); };
		return {first(x), first(y)};
	}

	std::array<int, 2> SunTileSlot(const SunTile& tile)
	{
		int column = (tile.level % 2) * SunLevelTexels + static_cast<int>(Wrapped(tile.x)) * SunTileTexels;
		// rows run down the atlas as y runs up the light
		int row = (tile.level / 2) * SunLevelTexels + static_cast<int>(SunWindowTiles - 1 - Wrapped(tile.y)) * SunTileTexels;
		return {column, row};
	}

	SunSquare SquareOf(const SunTile& tile)
	{
		double size = SunTileSize(tile.level);
		return {(static_cast<double>(tile.x) + 0.5) * size, (static_cast<double>(tile.y) + 0.5) * size, size * 0.5};
	}

	SunSquare SquareOf(int level, const SunWindow& window)
	{
		double size = SunTileSize(level);
		double half = SunWindowTiles * 0.5;
		return {(static_cast<double>(window.x) + half) * size, (static_cast<double>(window.y) + half) * size, size * half};
	}

	std::array<float, 16> SunTileClip(const SunBasis& basis, const SunTile& tile, const math::Vector3d& frame)
	{
		auto square = SquareOf(tile);
		double range = SunCeiling - SunFloor;
		auto row = [&](const math::Vector3d& axis, double from) {
			return std::array<double, 4>{axis.x / square.half, axis.y / square.half, axis.z / square.half, (math::Dot(frame, axis) - from) / square.half};
		};
		std::array<std::array<double, 4>, 4> rows{row(basis.right, square.x), row(basis.up, square.y),
			std::array<double, 4>{0.0, 0.0, -1.0 / range, (SunCeiling - frame.z) / range}, std::array<double, 4>{0.0, 0.0, 0.0, 1.0}};
		std::array<float, 16> clip{};
		for (std::size_t r = 0; r < 4; ++r)
		{
			for (std::size_t c = 0; c < 4; ++c)
				clip[r * 4 + c] = static_cast<float>(rows[r][c]);
		}
		return clip;
	}

	bool SquareTouches(const SunBasis& basis, const SunSquare& square, const math::Vector3d& mins, const math::Vector3d& maxs)
	{
		auto centre = (mins + maxs) * 0.5;
		auto extent = (maxs - mins) * 0.5;
		auto reaches = [&](const math::Vector3d& axis, double middle) {
			double at = math::Dot(centre, axis);
			double radius = std::abs(axis.x) * extent.x + std::abs(axis.y) * extent.y + std::abs(axis.z) * extent.z;
			return at + radius >= middle - square.half && at - radius <= middle + square.half;
		};
		return reaches(basis.right, square.x) && reaches(basis.up, square.y);
	}

	void FillSunConstants(float (&constants)[SunRegisters][4], const SunBasis& basis, const std::array<std::optional<SunWindow>, SunLevels>& windows,
		const math::Vector3d& frame, const math::Vector3d& sun, bool debug)
	{
		// light space taken from a whole number of the coarsest window's widths, so it stays small and every level's tiles
		// still fall on its slots
		double originX = 0.0;
		double originY = 0.0;
		for (int level = SunLevels - 1; level >= 0; --level)
		{
			const auto& window = windows[static_cast<std::size_t>(level)];
			if (!window)
				continue;
			double size = SunTileSize(level);
			double period = size * SunWindowTiles;
			originX = std::floor(static_cast<double>(window->x) * size / period) * period;
			originY = std::floor(static_cast<double>(window->y) * size / period) * period;
			break;
		}
		auto put = [&](int r, double x, double y, double z, double w) {
			constants[r][0] = static_cast<float>(x);
			constants[r][1] = static_cast<float>(y);
			constants[r][2] = static_cast<float>(z);
			constants[r][3] = static_cast<float>(w);
		};
		double range = SunCeiling - SunFloor;
		put(0, basis.right.x, basis.right.y, basis.right.z, math::Dot(frame, basis.right) - originX);
		put(1, basis.up.x, basis.up.y, basis.up.z, math::Dot(frame, basis.up) - originY);
		put(2, 0.0, 0.0, -1.0 / range, (SunCeiling - frame.z) / range);
		for (int level = 0; level < SunLevels; ++level)
		{
			const auto& window = windows[static_cast<std::size_t>(level)];
			double size = SunTileSize(level);
			if (!window)
			{
				// nothing is ever inside it
				put(3 + level, 1.0e9, 1.0e9, 1.0 / size, SunTexelSizes[static_cast<std::size_t>(level)]);
				put(7 + level, 0.0, 0.0, 0.0, 0.0);
				continue;
			}
			put(3 + level, static_cast<double>(window->x) * size - originX, static_cast<double>(window->y) * size - originY, 1.0 / size,
				SunTexelSizes[static_cast<std::size_t>(level)]);
			put(7 + level, 1.0, 0.0, 0.0, 0.0);
		}
		put(SunColourRegister, sun.x / 255.0, sun.y / 255.0, sun.z / 255.0, 1.0);
		put(SunTowardRegister, -basis.travel.x, -basis.travel.y, -basis.travel.z, 1.0 / SunAtlasTexels);
		put(13, debug ? 1.0 : 0.0, 0.0, 0.0, 0.0);
	}
}
