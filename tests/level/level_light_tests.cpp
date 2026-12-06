#include "gmx/level/level_light.h"
#include "level/test_level.h"

#include "gmx/world/keyvalue_text.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>

namespace
{
	/// The test level with a 512 unit square roof at height 200 over x and y from 0 to 512
	std::shared_ptr<gmx::level::Level> RoofedLevel()
	{
		auto level = gmx::level::test::MakeLevel();
		if (!level)
			return nullptr;
		auto normal = gmxmap::PackNormal(0.0f, 0.0f, 1.0f);
		for (auto [x, y] : {std::pair{0.0f, 0.0f}, {512.0f, 0.0f}, {512.0f, 512.0f}, {0.0f, 512.0f}})
			level->vertices.push_back({{x, y, 200.0f}, normal, {x, y}, {x / 16.0f + 0.5f, y / 16.0f + 0.5f}, 0xffffffffu, 0u});
		level->indices = {0, 2, 1, 0, 3, 2};
		gmxmap::Mesh roof{};
		roof.vertexCount = 4;
		roof.indexCount = 6;
		roof.chartWidth = 33;
		roof.chartHeight = 33;
		roof.luxelSize = 16.0f;
		roof.flags = gmxmap::MeshLightmapped;
		level->meshes.push_back(roof);
		auto& tile = level->tiles[0];
		tile.meshCount = 1;
		tile.boundsMax[0] = tile.boundsMax[1] = 512.0f;
		tile.boundsMax[2] = 200.0f;
		return level;
	}

	/// The test level with a closed room from 0 to 512 on x and y and 0 to 200 high: four walls and a roof, 16 thick. The
	/// wall at x 0 faces into the room and has a chart, 16 units a luxel
	std::shared_ptr<gmx::level::Level> ClosedRoomLevel()
	{
		auto level = gmx::level::test::MakeLevel();
		if (!level)
			return nullptr;
		auto quad = [&](std::array<gmx::math::Vector3f, 4> corners, gmx::math::Vector3f normal, bool charted) {
			auto first = static_cast<std::uint32_t>(level->vertices.size());
			auto packed = gmxmap::PackNormal(normal.x, normal.y, normal.z);
			for (const auto& c : corners)
				level->vertices.push_back({{c.x, c.y, c.z}, packed, {c.y, c.z}, {c.y / 16.0f + 0.5f, c.z / 16.0f + 0.5f}, 0xffffffffu, 0u});
			auto indexFirst = static_cast<std::uint32_t>(level->indices.size());
			for (std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u})
				level->indices.push_back(i);
			gmxmap::Mesh mesh{};
			mesh.vertexFirst = first;
			mesh.vertexCount = 4;
			mesh.indexFirst = indexFirst;
			mesh.indexCount = 6;
			mesh.flags = gmxmap::MeshLightmapped;
			if (charted)
			{
				mesh.chartWidth = 33;
				mesh.chartHeight = 14;
				mesh.luxelSize = 16.0f;
			}
			level->meshes.push_back(mesh);
		};
		quad({{{0, 0, 0}, {0, 512, 0}, {0, 512, 200}, {0, 0, 200}}}, {1, 0, 0}, true);
		quad({{{512, 0, 0}, {512, 512, 0}, {512, 512, 200}, {512, 0, 200}}}, {-1, 0, 0}, false);
		quad({{{0, 0, 0}, {512, 0, 0}, {512, 0, 200}, {0, 0, 200}}}, {0, 1, 0}, false);
		quad({{{0, 512, 0}, {512, 512, 0}, {512, 512, 200}, {0, 512, 200}}}, {0, -1, 0}, false);
		quad({{{0, 0, 200}, {512, 0, 200}, {512, 512, 200}, {0, 512, 200}}}, {0, 0, -1}, false);
		// the walls and roof are 16 thick, as brushes are
		quad({{{-16, -16, 0}, {-16, 528, 0}, {-16, 528, 216}, {-16, -16, 216}}}, {-1, 0, 0}, false);
		quad({{{528, -16, 0}, {528, 528, 0}, {528, 528, 216}, {528, -16, 216}}}, {1, 0, 0}, false);
		quad({{{-16, -16, 0}, {528, -16, 0}, {528, -16, 216}, {-16, -16, 216}}}, {0, -1, 0}, false);
		quad({{{-16, 528, 0}, {528, 528, 0}, {528, 528, 216}, {-16, 528, 216}}}, {0, 1, 0}, false);
		quad({{{-16, -16, 216}, {528, -16, 216}, {528, 528, 216}, {-16, 528, 216}}}, {0, 0, 1}, false);
		auto& tile = level->tiles[0];
		tile.meshCount = static_cast<std::uint32_t>(level->meshes.size());
		tile.boundsMin[0] = tile.boundsMin[1] = -16.0f;
		tile.boundsMax[0] = tile.boundsMax[1] = 528.0f;
		tile.boundsMax[2] = 216.0f;
		return level;
	}

	gmx::world::SkyLight Overhead()
	{
		gmx::world::SkyLight sky;
		sky.direction = {0.0, 0.0, -1.0};
		sky.sun = {255.0, 255.0, 255.0};
		sky.ambient = {25.5, 25.5, 25.5};
		return sky;
	}

	const gmx::math::Vector3f& GroundTexel(const gmx::level::Level& level, const gmx::level::LevelLight& light, double x, double y)
	{
		const auto* column = level.ColumnAt(level.TileIndexOf(x), level.TileIndexOf(y));
		auto index = static_cast<std::size_t>(column - level.columns.data());
		const auto& texture = light.columns[index];
		auto i = static_cast<int>((x - column->record.index[0] * level.TileSize()) / gmx::level::GroundTexel);
		auto j = static_cast<int>((y - column->record.index[1] * level.TileSize()) / gmx::level::GroundTexel);
		return texture.texels[static_cast<std::size_t>(j) * texture.width + i];
	}
}

TEST(LevelLight, TheRoofShadesTheGroundUnderIt)
{
	auto level = RoofedLevel();
	ASSERT_TRUE(level);
	auto light = gmx::level::LightLevel(*level, Overhead(), {}, nullptr, 2);
	ASSERT_EQ(light.columns.size(), level->columns.size());
	// under the roof the sky its sides let in, beside it the sun and all of the sky
	auto under = GroundTexel(*level, light, 256, 256).x;
	EXPECT_GT(under, 0.03f);
	EXPECT_LT(under, 0.09f);
	EXPECT_NEAR(GroundTexel(*level, light, 2048, 2048).x, 1.1f, 2e-3f);
	EXPECT_NEAR(GroundTexel(*level, light, -2048, 256).x, 1.1f, 2e-3f);
}

TEST(LevelLight, GroundFarFromTheRoofSeesAllOfTheSky)
{
	auto level = RoofedLevel();
	ASSERT_TRUE(level);
	auto sky = Overhead();
	sky.sun = {};
	auto light = gmx::level::LightLevel(*level, sky, {}, nullptr, 2);
	EXPECT_NEAR(GroundTexel(*level, light, -6000, -6000).x, 0.1f, 5e-4f);
	EXPECT_NEAR(GroundTexel(*level, light, 6000, -6000).x, 0.1f, 5e-4f);
}

TEST(LevelLight, TheRoofItselfIsInTheSun)
{
	auto level = RoofedLevel();
	ASSERT_TRUE(level);
	auto light = gmx::level::LightLevel(*level, Overhead(), {}, nullptr, 1);
	const auto& chart = light.meshes[0];
	ASSERT_EQ(chart.width, 33);
	ASSERT_EQ(chart.height, 33);
	EXPECT_NEAR(chart.texels[16 * 33 + 16].x, 1.1f, 1e-3f);
	EXPECT_NEAR(chart.texels[0].x, 1.1f, 1e-3f);
}

TEST(LevelLight, NoLightGetsIntoAClosedRoom)
{
	auto level = ClosedRoomLevel();
	ASSERT_TRUE(level);
	// a sun 56 degrees up, shining toward the wall under test
	auto sky = Overhead();
	sky.direction = gmx::math::Normalized(gmx::math::Vector3d{-0.559, 0.0, -0.829});
	auto light = gmx::level::LightLevel(*level, sky, {}, nullptr, 2);
	const auto& chart = light.meshes[0];
	ASSERT_EQ(chart.width, 33);
	ASSERT_EQ(chart.height, 14);
	float brightest = 0.0f;
	int at = 0;
	for (int i = 0; i < static_cast<int>(chart.texels.size()); ++i)
	{
		if (chart.texels[i].x > brightest)
		{
			brightest = chart.texels[i].x;
			at = i;
		}
	}
	EXPECT_LT(brightest, 0.005f) << "luxel " << at % chart.width << ", " << at / chart.width;
}

TEST(LevelLight, ModelsInTheOpenGetTheOpenGroundsCube)
{
	auto level = RoofedLevel();
	ASSERT_TRUE(level);
	auto sky = Overhead();
	std::vector<gmx::math::Vector3d> points{{-6000.0, -6000.0, -50.0}, {256.0, 256.0, 50.0}};
	auto cubes = gmx::level::AmbientCubes(*level, sky, nullptr, points, 2);
	ASSERT_EQ(cubes.size(), 2u);
	auto open = gmx::world::OpenGroundAmbient(sky, gmx::level::GroundReflectivity);
	for (std::size_t face = 0; face < 6; ++face)
		EXPECT_NEAR(cubes[0].faces[face].x, open[face].x, 1e-3) << "face " << face;
	// under the roof: less sky from above, and the shaded ground under it reflects less
	EXPECT_LT(cubes[1].faces[4].x, open[4].x * 0.9);
	EXPECT_LT(cubes[1].faces[5].x, open[5].x * 0.5);
}

TEST(LevelLight, SurfacesSeeTheSkyByWhichWayTheyFace)
{
	auto sky = Overhead();
	EXPECT_NEAR(gmx::level::SurfaceLight(sky, {0, 0, 1}, 0.0).x, 0.1f, 1e-6f);
	EXPECT_NEAR(gmx::level::SurfaceLight(sky, {1, 0, 0}, 1.0).x, 0.05f, 1e-6f);
	EXPECT_NEAR(gmx::level::SurfaceLight(sky, {0, 0, -1}, 1.0).x, 0.0f, 1e-6f);
	EXPECT_NEAR(gmx::level::SurfaceLight(sky, {0, 0, 1}, 0.0, 0.5).x, 0.05f, 1e-6f);
}

// The map gmxc wrote, from GMX_LEVEL_TEST_MAP, lit by its light_environment. Skipped without it
TEST(LevelLight, CompiledMapPrintsItsLight)
{
	char* path = nullptr;
	std::size_t size = 0;
	if (_dupenv_s(&path, &size, "GMX_LEVEL_TEST_MAP") != 0 || !path)
		GTEST_SKIP() << "GMX_LEVEL_TEST_MAP isn't set";
	std::ifstream file(path, std::ios::binary);
	std::free(path);
	std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	gmxmap::Map map;
	std::string error;
	ASSERT_TRUE(gmxmap::Load(data.data(), data.size(), map, &error)) << error;
	auto level = gmx::level::Level::Load("test", map);
	ASSERT_TRUE(level.has_value()) << level.error();
	auto sky = gmx::world::SkyLightOf(gmx::world::ParseKeyValueBlocks((*level)->entities), false);
	ASSERT_TRUE(sky);
	std::printf("sun travels %.3f %.3f %.3f, sun %.0f ambient %.0f\n", sky->direction.x, sky->direction.y, sky->direction.z, sky->sun.x,
		sky->ambient.x);
	auto light = gmx::level::LightLevel(**level, *sky, gmx::world::LampsOf(gmx::world::ParseKeyValueBlocks((*level)->entities), false), nullptr, 4);
	for (std::size_t m = 0; m < (*level)->meshes.size(); ++m)
	{
		const auto& mesh = (*level)->meshes[m];
		const auto& chart = light.meshes[m];
		float low = 1e9f, high = -1e9f;
		for (const auto& texel : chart.texels)
		{
			low = std::min(low, texel.x);
			high = std::max(high, texel.x);
		}
		std::printf("mesh %zu %s: chart %ux%u luxel %.1f, light %.3f to %.3f\n", m, (*level)->MaterialName(mesh.material).c_str(),
			mesh.chartWidth, mesh.chartHeight, mesh.luxelSize, low, high);
	}
	for (double y : {700.0, 400.0, 0.0, -600.0})
	{
		for (double x : {-1000.0, -300.0, 300.0, 1000.0})
			std::printf("%7.3f", GroundTexel(**level, light, x, y).x);
		std::printf("   ground at y %.0f\n", y);
	}
}
