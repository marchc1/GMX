#include "gmx/level/level_light.h"
#include "level/test_level.h"

#include "gmx/world/keyvalue_text.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>

namespace
{
	using gmx::level::test::AddQuad;

	/// The test level with a 512 unit square roof at height 200 over x and y from 0 to 512
	std::shared_ptr<gmx::level::Level> RoofedLevel()
	{
		auto level = gmx::level::test::MakeLevel();
		if (!level)
			return nullptr;
		AddQuad(*level, {{{0, 0, 200}, {512, 0, 200}, {512, 512, 200}, {0, 512, 200}}}, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 33, 33);
		return level;
	}

	/// The test level with a closed room from 0 to 512 on x and y and 0 to 200 high: four walls and a roof, 16 thick. The
	/// wall at x 0 faces into the room and has a chart, 16 units a luxel
	std::shared_ptr<gmx::level::Level> ClosedRoomLevel()
	{
		auto level = gmx::level::test::MakeLevel();
		if (!level)
			return nullptr;
		AddQuad(*level, {{{0, 0, 0}, {0, 512, 0}, {0, 512, 200}, {0, 0, 200}}}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 33, 14);
		AddQuad(*level, {{{512, 0, 0}, {512, 512, 0}, {512, 512, 200}, {512, 0, 200}}}, {-1, 0, 0});
		AddQuad(*level, {{{0, 0, 0}, {512, 0, 0}, {512, 0, 200}, {0, 0, 200}}}, {0, 1, 0});
		AddQuad(*level, {{{0, 512, 0}, {512, 512, 0}, {512, 512, 200}, {0, 512, 200}}}, {0, -1, 0});
		AddQuad(*level, {{{0, 0, 200}, {512, 0, 200}, {512, 512, 200}, {0, 512, 200}}}, {0, 0, -1});
		// the walls and roof are 16 thick, as brushes are
		AddQuad(*level, {{{-16, -16, 0}, {-16, 528, 0}, {-16, 528, 216}, {-16, -16, 216}}}, {-1, 0, 0});
		AddQuad(*level, {{{528, -16, 0}, {528, 528, 0}, {528, 528, 216}, {528, -16, 216}}}, {1, 0, 0});
		AddQuad(*level, {{{-16, -16, 0}, {528, -16, 0}, {528, -16, 216}, {-16, -16, 216}}}, {0, -1, 0});
		AddQuad(*level, {{{-16, 528, 0}, {528, 528, 0}, {528, 528, 216}, {-16, 528, 216}}}, {0, 1, 0});
		AddQuad(*level, {{{-16, -16, 216}, {528, -16, 216}, {528, 528, 216}, {-16, 528, 216}}}, {0, 0, 1});
		return level;
	}

	/// The chart light where a ray first meets the front of a mesh with a chart
	std::optional<gmx::math::Vector3f> ChartLightAlong(const gmx::level::Level& level, const gmx::level::LevelLight& light,
		const gmx::math::Vector3d& origin, const gmx::math::Vector3d& direction)
	{
		using gmx::math::Vector3d;
		double nearest = 1e300;
		std::optional<gmx::math::Vector3f> found;
		for (const auto& tile : level.tiles)
		{
			auto corner = level.Corner(tile);
			for (std::uint32_t m = tile.meshFirst; m < tile.meshFirst + tile.meshCount; ++m)
			{
				const auto& mesh = level.meshes[m];
				const auto& chart = light.meshes[m];
				if (chart.texels.empty())
					continue;
				for (std::uint32_t t = 0; t + 2 < mesh.indexCount; t += 3)
				{
					const gmxmap::Vertex* v[3];
					Vector3d p[3];
					for (int k = 0; k < 3; ++k)
					{
						v[k] = &level.vertices[mesh.vertexFirst + level.indices[mesh.indexFirst + t + k]];
						p[k] = corner + Vector3d{v[k]->position[0], v[k]->position[1], v[k]->position[2]};
					}
					float nx = 0, ny = 0, nz = 0;
					gmxmap::UnpackNormal(v[0]->normal, nx, ny, nz);
					if (gmx::math::Dot(Vector3d{nx, ny, nz}, direction) >= 0.0)
						continue;
					// Moller-Trumbore
					auto e1 = p[1] - p[0], e2 = p[2] - p[0];
					auto h = gmx::math::Cross(direction, e2);
					double a = gmx::math::Dot(e1, h);
					if (std::abs(a) < 1e-12)
						continue;
					auto s = origin - p[0];
					double u = gmx::math::Dot(s, h) / a;
					auto q = gmx::math::Cross(s, e1);
					double w = gmx::math::Dot(direction, q) / a;
					double distance = gmx::math::Dot(e2, q) / a;
					if (u < 0.0 || w < 0.0 || u + w > 1.0 || distance <= 0.01 || distance >= nearest)
						continue;
					nearest = distance;
					double lx = v[0]->luxel[0] * (1 - u - w) + v[1]->luxel[0] * u + v[2]->luxel[0] * w;
					double ly = v[0]->luxel[1] * (1 - u - w) + v[1]->luxel[1] * u + v[2]->luxel[1] * w;
					int cx = std::clamp(static_cast<int>(lx), 0, chart.width - 1), cy = std::clamp(static_cast<int>(ly), 0, chart.height - 1);
					found = chart.texels[static_cast<std::size_t>(cy) * chart.width + cx];
				}
			}
		}
		return found;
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
	// as the game lights it, with HDR
	auto sky = gmx::world::SkyLightOf(gmx::world::ParseKeyValueBlocks((*level)->entities), true);
	ASSERT_TRUE(sky);
	std::printf("sun travels %.3f %.3f %.3f, sun %.0f ambient %.0f\n", sky->direction.x, sky->direction.y, sky->direction.z, sky->sun.x,
		sky->ambient.x);
	auto light = gmx::level::LightLevel(**level, *sky, gmx::world::LampsOf(gmx::world::ParseKeyValueBlocks((*level)->entities), true), nullptr, 16);
	// GMX_LEVEL_LIGHT_RAYS: "x y z dx dy dz" rays split by ';', the light where each meets a mesh
	char* rays = nullptr;
	if (_dupenv_s(&rays, &size, "GMX_LEVEL_LIGHT_RAYS") == 0 && rays)
	{
		std::string list(rays);
		std::free(rays);
		for (std::size_t start = 0; start < list.size();)
		{
			auto end = std::min(list.find(';', start), list.size());
			double x = 0, y = 0, z = 0, dx = 0, dy = 0, dz = 0;
			if (sscanf_s(list.substr(start, end - start).c_str(), "%lf %lf %lf %lf %lf %lf", &x, &y, &z, &dx, &dy, &dz) == 6)
			{
				auto texel = ChartLightAlong(**level, light, {x, y, z}, gmx::math::Normalized(gmx::math::Vector3d{dx, dy, dz}));
				if (texel)
					std::printf("ray %.0f %.0f %.0f %.2f %.2f %.2f: light %.4f %.4f %.4f\n", x, y, z, dx, dy, dz, texel->x, texel->y, texel->z);
				else
					std::printf("ray %.0f %.0f %.0f %.2f %.2f %.2f: no mesh\n", x, y, z, dx, dy, dz);
			}
			start = end + 1;
		}
	}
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
		{
			if ((*level)->ColumnAt((*level)->TileIndexOf(x), (*level)->TileIndexOf(y)))
				std::printf("%7.3f", GroundTexel(**level, light, x, y).x);
			else
				std::printf("      -");
		}
		std::printf("   ground at y %.0f\n", y);
	}
}
