#include "gmx/level/level.h"
#include "gmx/level/level_trace.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>

namespace
{
	/// A cube from (0, 0, 0) to (64, 64, 64) in tile (0, 0, 0), flat ground at height -100 over the columns from -1 to 0 on
	/// x and y, and a sea up to -50
	std::shared_ptr<gmx::level::Level> MakeLevel()
	{
		gmxmap::Map map;
		gmxmap::StringTable strings;
		gmxmap::Material material{};
		material.name = strings.Add("concrete/concretefloor001a");
		material.surfaceProp = strings.Add("concrete");
		map.lumps[gmxmap::MaterialsLump].data = gmxmap::BytesOf(std::vector<gmxmap::Material>{material});

		gmxmap::HullData data;
		for (int corner = 0; corner < 8; ++corner)
			data.vertices.push_back({{corner & 1 ? 64.0f : 0.0f, corner & 2 ? 64.0f : 0.0f, corner & 4 ? 64.0f : 0.0f}});
		data.planes = {{{1, 0, 0}, 64, 0}, {{-1, 0, 0}, 0, 0}, {{0, 1, 0}, 64, 0}, {{0, -1, 0}, 0, 0}, {{0, 0, 1}, 64, 0},
			{{0, 0, -1}, 0, 0}};
		map.lumps[gmxmap::HullDataLump].data = gmxmap::WriteHullData(data);
		gmxmap::Hull hull{0, 8, 0, 6, gmxmap::ContentsSolid, 0};
		map.lumps[gmxmap::HullsLump].data = gmxmap::BytesOf(std::vector<gmxmap::Hull>{hull});
		map.lumps[gmxmap::PiecesLump].data = gmxmap::BytesOf(std::vector<gmxmap::Piece>{{0, gmxmap::NoIndex}});

		gmxmap::Tile tile{};
		tile.pieceCount = 1;
		tile.lodNode = gmxmap::NoIndex;
		for (int axis = 0; axis < 3; ++axis)
			tile.boundsMax[axis] = 64.0f;
		map.lumps[gmxmap::TilesLump].data = gmxmap::BytesOf(std::vector<gmxmap::Tile>{tile});

		gmxmap::World world{};
		world.tileSize = 8192.0;
		world.heightSpacing = 512.0;
		world.heightScale = 1.0;
		world.heightOffset = -100.0;
		world.samplesPerColumn = 17;
		world.tileCount = 1;
		world.columnCount = 4;
		world.seaCount = 1;
		map.lumps[gmxmap::WorldLump].data = gmxmap::BytesOf(std::vector<gmxmap::World>{world});

		std::vector<gmxmap::Column> columns;
		gmxmap::Bytes samples;
		gmxmap::ColumnSamples flat;
		flat.heights.assign(17 * 17, 0);
		flat.blend.assign(17 * 17 * 3, 0);
		flat.holes.assign((17 * 17 + 7) / 8, 0);
		for (int y = -1; y <= 0; ++y)
		{
			for (int x = -1; x <= 0; ++x)
			{
				gmxmap::Column column{};
				column.index[0] = x;
				column.index[1] = y;
				column.dataOffset = 4 * sizeof(gmxmap::Column) + samples.size();
				columns.push_back(column);
				gmxmap::WriteColumnSamples(flat, samples);
			}
		}
		auto columnLump = gmxmap::BytesOf(columns);
		columnLump.insert(columnLump.end(), samples.begin(), samples.end());
		map.lumps[gmxmap::ColumnsLump].data = columnLump;

		gmxmap::Sea sea{};
		sea.surface = -50.0;
		sea.bottom = -1000.0;
		sea.areaMin[0] = sea.areaMin[1] = -1e6;
		sea.areaMax[0] = sea.areaMax[1] = 1e6;
		sea.surfaceMaterial = 0;
		sea.undersideMaterial = gmxmap::NoIndex;
		sea.contents = gmxmap::ContentsWater;
		map.lumps[gmxmap::SeasLump].data = gmxmap::BytesOf(std::vector<gmxmap::Sea>{sea});
		map.lumps[gmxmap::StringsLump].data = strings.Write();

		auto level = gmx::level::Level::Load("test", map);
		EXPECT_TRUE(level.has_value()) << (level ? "" : level.error());
		return level ? *level : nullptr;
	}

	constexpr std::uint32_t MaskSolid = gmxmap::ContentsSolid;
}

TEST(LevelTrace, RayStopsOnTheCubesTop)
{
	auto level = MakeLevel();
	ASSERT_TRUE(level);
	auto hit = gmx::level::Trace(*level, {32, 32, 200}, {0, 0, -200}, {}, MaskSolid);
	ASSERT_LT(hit.fraction, 1.0);
	EXPECT_NEAR(200.0 - 200.0 * hit.fraction, 64.0, 0.1);
	EXPECT_EQ(hit.normal, (gmx::math::Vector3d{0, 0, 1}));
	EXPECT_DOUBLE_EQ(hit.distance, 64.0);
	EXPECT_EQ(hit.contents, gmxmap::ContentsSolid);
	EXPECT_EQ(hit.material, 0u);
	EXPECT_FALSE(hit.startSolid);
}

TEST(LevelTrace, BoxStopsItsExtentShortOfTheCube)
{
	auto level = MakeLevel();
	ASSERT_TRUE(level);
	auto hit = gmx::level::Trace(*level, {-100, 32, 32}, {200, 0, 0}, {16, 16, 16}, MaskSolid);
	ASSERT_LT(hit.fraction, 1.0);
	EXPECT_NEAR(-100.0 + 200.0 * hit.fraction, -16.0, 0.1);
	EXPECT_EQ(hit.normal, (gmx::math::Vector3d{-1, 0, 0}));
}

TEST(LevelTrace, RayLandsOnTheGround)
{
	auto level = MakeLevel();
	ASSERT_TRUE(level);
	auto hit = gmx::level::Trace(*level, {1000, -700, 0}, {0, 0, -1000}, {}, MaskSolid);
	ASSERT_LT(hit.fraction, 1.0);
	EXPECT_NEAR(-1000.0 * hit.fraction, -100.0, 0.1);
	EXPECT_NEAR(hit.normal.z, 1.0, 1e-9);
	EXPECT_EQ(hit.material, 0u);
}

TEST(LevelTrace, BoxSlidesAlongTheGround)
{
	auto level = MakeLevel();
	ASSERT_TRUE(level);
	// a player's hull resting just above flat ground, moving across many cells
	auto hit = gmx::level::Trace(*level, {-3000, -3000, -100 + 36 + 0.1}, {2500, 1800, 0}, {16, 16, 36}, MaskSolid);
	EXPECT_EQ(hit.fraction, 1.0);
	EXPECT_FALSE(hit.startSolid);
}

TEST(LevelTrace, UnderTheGroundIsSolid)
{
	auto level = MakeLevel();
	ASSERT_TRUE(level);
	auto hit = gmx::level::Trace(*level, {500, 500, -150}, {0, 0, 0}, {}, MaskSolid);
	EXPECT_TRUE(hit.startSolid);
	EXPECT_EQ(gmx::level::PointContents(*level, {500, 500, -150}), gmxmap::ContentsSolid);
	EXPECT_EQ(gmx::level::PointContents(*level, {500, 500, -40}), 0u);
}

TEST(LevelTrace, TheSeaIsWaterAboveTheGround)
{
	auto level = MakeLevel();
	ASSERT_TRUE(level);
	EXPECT_EQ(gmx::level::PointContents(*level, {500, 500, -60}), gmxmap::ContentsWater);
	EXPECT_EQ(gmx::level::PointContents(*level, {500, 500, -120}), gmxmap::ContentsSolid);
	EXPECT_EQ(gmx::level::PointContents(*level, {20000, 500, -60}), gmxmap::ContentsWater);
	auto hit = gmx::level::Trace(*level, {20000, 0, 0}, {0, 0, -100}, {}, gmxmap::ContentsWater);
	ASSERT_LT(hit.fraction, 1.0);
	EXPECT_NEAR(-100.0 * hit.fraction, -50.0, 0.1);
	EXPECT_EQ(hit.contents, gmxmap::ContentsWater);
}

TEST(LevelTrace, PointInsideTheCubeIsSolid)
{
	auto level = MakeLevel();
	ASSERT_TRUE(level);
	EXPECT_EQ(gmx::level::PointContents(*level, {10, 10, 10}), gmxmap::ContentsSolid);
	EXPECT_EQ(gmx::level::PointContents(*level, {10, 10, 70}), 0u);
}

TEST(LevelTrace, GroundHeightFollowsTheTriangles)
{
	auto level = MakeLevel();
	ASSERT_TRUE(level);
	auto height = level->GroundHeight(123.0, -456.0);
	ASSERT_TRUE(height);
	EXPECT_DOUBLE_EQ(*height, -100.0);
	EXPECT_FALSE(level->GroundHeight(9000.0, 0.0));
}

// A map gmxc wrote, from GMX_LEVEL_TEST_MAP. Skipped without it
TEST(LevelTrace, CompiledMapLoadsAndTraces)
{
	char* path = nullptr;
	std::size_t size = 0;
	if (_dupenv_s(&path, &size, "GMX_LEVEL_TEST_MAP") != 0 || !path)
		GTEST_SKIP() << "GMX_LEVEL_TEST_MAP isn't set";
	std::ifstream file(path, std::ios::binary);
	std::free(path);
	ASSERT_TRUE(file);
	std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

	ASSERT_TRUE(gmxmap::HasDirectory(data.data(), data.size()));
	gmxmap::Map map;
	std::string error;
	ASSERT_TRUE(gmxmap::Load(data.data(), data.size(), map, &error)) << error;
	auto level = gmx::level::Level::Load("test", map);
	ASSERT_TRUE(level.has_value()) << level.error();
	EXPECT_FALSE((*level)->tiles.empty());

	// down onto whatever is under the origin, then a player's hull across the map
	auto hit = gmx::level::Trace(**level, {0, -256, 4096}, {0, 0, -8192}, {}, MaskSolid);
	EXPECT_LT(hit.fraction, 1.0);
	std::printf("down from (0 -256 4096): stops at z %.3f, normal %.3f %.3f %.3f, material %s\n", 4096.0 - 8192.0 * hit.fraction,
		hit.normal.x, hit.normal.y, hit.normal.z, (*level)->MaterialName(hit.material).c_str());
	for (const auto& tile : (*level)->tiles)
	{
		auto bounds = (*level)->BoundsOf(tile);
		std::printf("tile %d %d %d: %u meshes, %u pieces, %u instances, bounds %.0f %.0f %.0f to %.0f %.0f %.0f\n", tile.index[0],
			tile.index[1], tile.index[2], tile.meshCount, tile.pieceCount, tile.instanceCount, bounds.min.x, bounds.min.y, bounds.min.z,
			bounds.max.x, bounds.max.y, bounds.max.z);
	}
}
