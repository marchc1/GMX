#include "gmx/level/level.h"
#include "gmx/level/level_trace.h"
#include "level/test_level.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <tuple>

namespace
{
	using gmx::level::test::MakeLevel;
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

TEST(LevelTrace, HugeSweepsHitWhatShortOnesDo)
{
	auto level = MakeLevel();
	ASSERT_TRUE(level);
	// from far above and far out, ending far below: only the part over the level is walked
	auto hit = gmx::level::Trace(*level, {1000, -700, 1e12}, {0, 0, -2e12}, {}, MaskSolid);
	ASSERT_LT(hit.fraction, 1.0);
	EXPECT_NEAR(1e12 - 2e12 * hit.fraction, -100.0, 1.0);
	auto across = gmx::level::Trace(*level, {-1e15, 32, 32}, {2e15, 0, 0}, {}, MaskSolid);
	ASSERT_LT(across.fraction, 1.0);
	EXPECT_EQ(across.normal, (gmx::math::Vector3d{-1, 0, 0}));
	auto box = gmx::level::Trace(*level, {1000, -700, 0}, {}, {1e12, 1e12, 1e12}, MaskSolid);
	EXPECT_TRUE(box.startSolid);
}

TEST(LevelTrace, BigBoxesAreWalkedInFewPieces)
{
	auto level = MakeLevel();
	ASSERT_TRUE(level);
	constexpr double most = 1.7976931348623157e308;
	gmx::math::Vector3d delta{0, 1e-207, most}, extents{1e-159, 1e9, 9e15};
	double enter = 0.0, leave = 0.0;
	ASSERT_TRUE(gmx::level::SweepWithin(*level, {}, delta, extents, enter, leave));
	EXPECT_EQ(gmx::level::PiecesOf(*level, delta, enter, leave, extents), 1);
	auto hit = gmx::level::Trace(*level, {}, delta, extents, MaskSolid);
	EXPECT_TRUE(hit.startSolid);

	// big enough that squaring overflows
	gmx::math::Vector3d huge{2e243, 2e243, 2e243};
	ASSERT_TRUE(gmx::level::SweepWithin(*level, {}, huge, huge, enter, leave));
	EXPECT_EQ(gmx::level::PiecesOf(*level, huge, enter, leave, huge), 1);
}

TEST(LevelTrace, NonFiniteSweepsHitNothing)
{
	auto level = MakeLevel();
	ASSERT_TRUE(level);
	double inf = INFINITY, nan = NAN;
	for (const auto& [start, delta, extents] : {std::tuple<gmx::math::Vector3d, gmx::math::Vector3d, gmx::math::Vector3d>{{inf, 0, 0}, {-inf, 0, 0}, {}},
			 {{0, 0, 1e300}, {0, 0, -inf}, {}}, {{nan, nan, nan}, {0, 0, -100}, {}}, {{32, 32, 200}, {0, 0, nan}, {}},
			 {{32, 32, 200}, {0, 0, -200}, {inf, inf, inf}}})
	{
		auto hit = gmx::level::Trace(*level, start, delta, extents, MaskSolid);
		EXPECT_EQ(hit.fraction, 1.0);
		EXPECT_FALSE(hit.startSolid);
	}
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

TEST(LevelTrace, ShapesAloneTraceAsWholeVertices)
{
	auto whole = MakeLevel(true);
	auto shapes = MakeLevel(true, gmx::level::VertexUse::Shape);
	ASSERT_TRUE(whole && shapes);
	EXPECT_TRUE(shapes->vertices.empty());
	ASSERT_EQ(shapes->VertexCount(), whole->VertexCount());
	for (std::size_t v = 0; v < whole->VertexCount(); ++v)
	{
		auto a = whole->Shape(v), b = shapes->Shape(v);
		EXPECT_EQ(std::memcmp(&a, &b, sizeof(a)), 0);
	}
	EXPECT_EQ(shapes->meshBounds.size(), whole->meshBounds.size());
	struct Ray
	{
		gmx::math::Vector3d start, delta, extents;
	};
	for (const auto& ray : {Ray{{1100, 1100, 500}, {0, 0, -1000}, {}}, Ray{{1100, 1100, 500}, {0, 0, -1000}, {16, 16, 16}},
			 Ray{{800, 1100, 45}, {400, 0, 0}, {}}, Ray{{32, 32, 200}, {0, 0, -200}, {}}})
	{
		auto a = gmx::level::Trace(*whole, ray.start, ray.delta, ray.extents, MaskSolid);
		auto b = gmx::level::Trace(*shapes, ray.start, ray.delta, ray.extents, MaskSolid);
		EXPECT_EQ(a.fraction, b.fraction);
		EXPECT_EQ(a.normal, b.normal);
	}
}

TEST(LevelTrace, RayLandsOnACollidingMesh)
{
	auto level = MakeLevel(true);
	ASSERT_TRUE(level);
	auto hit = gmx::level::Trace(*level, {1100, 1100, 500}, {0, 0, -1000}, {}, MaskSolid);
	ASSERT_LT(hit.fraction, 1.0);
	EXPECT_NEAR(500.0 - 1000.0 * hit.fraction, 50.0, 0.1);
	EXPECT_NEAR(hit.normal.y, -0.4472136, 1e-6);
	EXPECT_NEAR(hit.normal.z, 0.8944272, 1e-6);
	EXPECT_EQ(hit.material, 0u);
}

TEST(LevelTrace, BoxRestsOnACollidingMeshsSlope)
{
	auto level = MakeLevel(true);
	ASSERT_TRUE(level);
	auto hit = gmx::level::Trace(*level, {1100, 1100, 500}, {0, 0, -1000}, {16, 16, 16}, MaskSolid);
	ASSERT_LT(hit.fraction, 1.0);
	// its corner on the plane: 16 up for the box's half height, 8 more for its half width up the slope
	EXPECT_NEAR(500.0 - 1000.0 * hit.fraction, 74.0, 0.1);
}

TEST(LevelTrace, BoxPassesJustOverACollidingMesh)
{
	auto level = MakeLevel(true);
	ASSERT_TRUE(level);
	// the slope reaches 58 under the box, whose bottom is at 64
	auto hit = gmx::level::Trace(*level, {900, 1100, 80}, {400, 0, 0}, {16, 16, 16}, MaskSolid);
	EXPECT_EQ(hit.fraction, 1.0);
	EXPECT_FALSE(hit.startSolid);
}

TEST(LevelTrace, CollidingMeshIsSolidBehindItsFront)
{
	auto level = MakeLevel(true);
	ASSERT_TRUE(level);
	// 5 under the front, into the mesh's side
	auto hit = gmx::level::Trace(*level, {800, 1100, 45}, {400, 0, 0}, {}, MaskSolid);
	ASSERT_LT(hit.fraction, 1.0);
	EXPECT_NEAR(800.0 + 400.0 * hit.fraction, 1000.0, 0.1);
	EXPECT_NEAR(hit.normal.x, -1.0, 1e-6);
}

// A map gmxc wrote, from GMX_LEVEL_TEST_MAP. Skipped without it
TEST(LevelTrace, CompiledMapLoadsAndTraces)
{
	std::string path;
#ifdef _WIN32
	char* value = nullptr;
	std::size_t length = 0;
	if (_dupenv_s(&value, &length, "GMX_LEVEL_TEST_MAP") == 0 && value)
		path = value;
	std::free(value);
#else
	if (const char* value = std::getenv("GMX_LEVEL_TEST_MAP"))
		path = value;
#endif
	if (path.empty())
		GTEST_SKIP() << "GMX_LEVEL_TEST_MAP isn't set";
	std::ifstream file(path, std::ios::binary);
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
