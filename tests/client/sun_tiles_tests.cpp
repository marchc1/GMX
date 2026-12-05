#include "gmx/client/sun_tiles.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>

namespace
{
	using gmx::math::Vector3d;
	namespace client = gmx::client;

	std::array<double, 4> Transform(const std::array<float, 16>& m, const Vector3d& p)
	{
		std::array<double, 4> out{};
		for (std::size_t r = 0; r < 4; ++r)
			out[r] = m[r * 4 + 0] * p.x + m[r * 4 + 1] * p.y + m[r * 4 + 2] * p.z + m[r * 4 + 3];
		return out;
	}

	struct Lookup
	{
		/// Where in its level's window, in tiles
		double intoX = 0.0;
		double intoY = 0.0;
		/// The atlas texel, column and row
		double column = 0.0;
		double row = 0.0;
		double depth = 0.0;
	};

	/// What gmx_sun_fxc.h works out for a point in the frame at a level, without its offsets and biases
	Lookup ShaderLookup(const float (&c)[client::SunRegisters][4], int level, const Vector3d& p)
	{
		auto light = [&](int r) { return c[r][0] * p.x + c[r][1] * p.y + c[r][2] * p.z + c[r][3]; };
		double x = light(0), y = light(1), z = light(2);
		const auto& tiles = c[3 + level];
		double periodX = x * tiles[2] / client::SunWindowTiles;
		double periodY = y * tiles[2] / client::SunWindowTiles;
		periodX -= std::floor(periodX);
		periodY -= std::floor(periodY);
		double cornerX = (level % 2) * client::SunLevelTexels;
		double cornerY = (level / 2) * client::SunLevelTexels;
		return {(x - tiles[0]) * tiles[2], (y - tiles[1]) * tiles[2], cornerX + periodX * client::SunLevelTexels,
			cornerY + (1.0 - periodY) * client::SunLevelTexels, z};
	}

	const Vector3d Travel{-0.4545, -0.4545, -0.766};
}

TEST(SunTiles, BasisIsOrthonormal)
{
	for (auto travel : {Travel, Vector3d{0.0, 0.0, -1.0}, Vector3d{1.0, 0.0, -0.1}})
	{
		auto basis = client::SunBasis::Of(travel);
		EXPECT_NEAR(gmx::math::Length(basis.right), 1.0, 1e-9);
		EXPECT_NEAR(gmx::math::Length(basis.up), 1.0, 1e-9);
		EXPECT_NEAR(gmx::math::Dot(basis.right, basis.up), 0.0, 1e-9);
		EXPECT_NEAR(gmx::math::Dot(basis.right, basis.travel), 0.0, 1e-9);
		EXPECT_NEAR(gmx::math::Dot(basis.up, basis.travel), 0.0, 1e-9);
	}
}

TEST(SunTiles, WindowStaysUntilTheEyeNearsItsEdge)
{
	auto basis = client::SunBasis::Of(Travel);
	double size = client::SunTileSize(0);
	Vector3d eye{-3200.0, -704.0, 900.0};
	auto window = client::WindowAround(basis, 0, eye, std::nullopt);
	// a step across a tile keeps it
	EXPECT_EQ(client::WindowAround(basis, 0, eye + basis.right * (size * 0.4), window), window);
	// the eye always has two tiles each way
	for (double step = 0.0; step < size * 20.0; step += size * 0.3)
	{
		auto moved = eye + basis.right * step + basis.up * (step * 0.5);
		window = client::WindowAround(basis, 0, moved, window);
		double x = gmx::math::Dot(moved, basis.right) / size - static_cast<double>(window.x);
		double y = gmx::math::Dot(moved, basis.up) / size - static_cast<double>(window.y);
		EXPECT_GE(x, 2.0);
		EXPECT_LE(x, client::SunWindowTiles - 2.0);
		EXPECT_GE(y, 2.0);
		EXPECT_LE(y, client::SunWindowTiles - 2.0);
	}
}

TEST(SunTiles, ClipHoldsTheTile)
{
	auto basis = client::SunBasis::Of(Travel);
	Vector3d frame{4096.0, -8192.0, 0.0};
	client::SunTile tile{1, -3, 7};
	auto square = client::SquareOf(tile);
	auto middle = basis.right * square.x + basis.up * square.y + basis.travel * 1000.0;
	auto clip = Transform(client::SunTileClip(basis, tile, frame), middle - frame);
	EXPECT_NEAR(clip[0], 0.0, 1e-4);
	EXPECT_NEAR(clip[1], 0.0, 1e-4);
	EXPECT_NEAR(clip[2], (client::SunCeiling - middle.z) / (client::SunCeiling - client::SunFloor), 1e-6);
	EXPECT_DOUBLE_EQ(clip[3], 1.0);
	auto corner = middle + basis.right * square.half + basis.up * square.half;
	clip = Transform(client::SunTileClip(basis, tile, frame), corner - frame);
	EXPECT_NEAR(clip[0], 1.0, 1e-4);
	EXPECT_NEAR(clip[1], 1.0, 1e-4);
	// nearer the sun along a ray is nearer in depth
	auto higher = Transform(client::SunTileClip(basis, tile, frame), middle - basis.travel * 500.0 - frame);
	EXPECT_LT(higher[2], Transform(client::SunTileClip(basis, tile, frame), middle - frame)[2]);
}

TEST(SunTiles, ShaderFindsWhereTheTileWasDrawn)
{
	auto basis = client::SunBasis::Of(Travel);
	Vector3d frame{-1200000.0, 900000.0, 0.0};
	Vector3d eye = frame + Vector3d{300.0, -200.0, 800.0};
	std::array<std::optional<client::SunWindow>, client::SunLevels> windows;
	for (int level = 0; level < client::SunLevels; ++level)
		windows[static_cast<std::size_t>(level)] = client::WindowAround(basis, level, eye, std::nullopt);
	float constants[client::SunRegisters][4];
	client::FillSunConstants(constants, basis, windows, frame, {255.0, 255.0, 255.0});
	for (auto offset : {Vector3d{0.0, 0.0, -150.0}, Vector3d{250.0, 130.0, 0.0}, Vector3d{-410.0, 90.0, 40.0}})
	{
		auto point = eye + offset;
		for (int level = 0; level < client::SunLevels; ++level)
		{
			double size = client::SunTileSize(level);
			client::SunTile tile{level, static_cast<std::int64_t>(std::floor(gmx::math::Dot(point, basis.right) / size)),
				static_cast<std::int64_t>(std::floor(gmx::math::Dot(point, basis.up) / size))};
			auto clip = Transform(client::SunTileClip(basis, tile, frame), point - frame);
			auto [column, row] = client::SunTileSlot(tile);
			double drawnColumn = column + (clip[0] * 0.5 + 0.5) * client::SunTileTexels;
			double drawnRow = row + (0.5 - clip[1] * 0.5) * client::SunTileTexels;
			auto lookup = ShaderLookup(constants, level, point - frame);
			EXPECT_GT(lookup.intoX, 0.0);
			EXPECT_LT(lookup.intoX, client::SunWindowTiles);
			EXPECT_NEAR(lookup.column, drawnColumn, 0.05) << level;
			EXPECT_NEAR(lookup.row, drawnRow, 0.05) << level;
			EXPECT_NEAR(lookup.depth, clip[2], 1e-5);
		}
	}
	EXPECT_FLOAT_EQ(constants[client::SunColourRegister][0], 1.0f);
}

TEST(SunTiles, LevelsWithoutAWindowHoldNothing)
{
	auto basis = client::SunBasis::Of({0.0, 0.0, -1.0});
	std::array<std::optional<client::SunWindow>, client::SunLevels> windows;
	windows[2] = client::WindowAround(basis, 2, {}, std::nullopt);
	float constants[client::SunRegisters][4];
	client::FillSunConstants(constants, basis, windows, {}, {});
	EXPECT_EQ(constants[7][0], 0.0f);
	EXPECT_EQ(constants[9][0], 1.0f);
	auto lookup = ShaderLookup(constants, 0, {10.0, 10.0, 0.0});
	EXPECT_LT(lookup.intoX, 0.0);
	lookup = ShaderLookup(constants, 2, {10.0, 10.0, 0.0});
	EXPECT_GT(lookup.intoX, 0.0);
	EXPECT_LT(lookup.intoX, client::SunWindowTiles);
}
