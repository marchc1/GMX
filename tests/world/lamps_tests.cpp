#include "gmx/world/lamps.h"

#include "gmx/level/level_light.h"
#include "level/test_level.h"
#include "math/sdk_reference.h"

#include <gtest/gtest.h>

#include <string>

namespace
{
	std::vector<gmx::world::Lamp> Lamps(const std::string& text)
	{
		return gmx::world::LampsOf(gmx::world::ParseKeyValueBlocks(text), false);
	}

	/// What a lamp gives at distance straight under it, in vrad's units
	double Brightness(const gmx::world::Lamp& lamp, double distance)
	{
		return lamp.intensity.x * gmx::world::LampFalloff(lamp, distance, {0.0, 0.0, 1.0});
	}
}

TEST(Lamps, TheColourIsTheBrightnessAtAHundredUnits)
{
	auto lamps = Lamps(R"({ "classname" "light" "origin" "0 0 0" "_light" "255 255 255 200" "_quadratic_attn" "1" })");
	ASSERT_EQ(lamps.size(), 1u);
	EXPECT_NEAR(Brightness(lamps[0], 100.0), 200.0, 1e-6);
	EXPECT_NEAR(Brightness(lamps[0], 200.0), 50.0, 1e-6);

	auto linear = Lamps(R"({ "classname" "light" "origin" "0 0 0" "_light" "255 255 255 200" "_linear_attn" "1" })");
	ASSERT_EQ(linear.size(), 1u);
	EXPECT_NEAR(Brightness(linear[0], 100.0), 200.0, 1e-6);
	EXPECT_NEAR(Brightness(linear[0], 400.0), 50.0, 1e-6);
}

TEST(Lamps, WithoutAttenuationALampDoesNotFallOff)
{
	auto lamps = Lamps(R"({ "classname" "light" "origin" "0 0 0" "_light" "255 255 255 200" })");
	ASSERT_EQ(lamps.size(), 1u);
	EXPECT_NEAR(Brightness(lamps[0], 10.0), 200.0, 1e-6);
	EXPECT_NEAR(Brightness(lamps[0], 5000.0), 200.0, 1e-6);
}

TEST(Lamps, FiftyPercentDistanceIsVradsCurve)
{
	auto lamps = Lamps(R"({ "classname" "light" "origin" "0 0 0" "_light" "255 255 255 255" "_fifty_percent_distance" "200" "_zero_percent_distance" "400" })");
	ASSERT_EQ(lamps.size(), 1u);
	// SetLightFalloffParams with the SDK's own solver
	float a = 0.0f, b = 1.0f, c = 0.0f;
	sdk::SolveInverseQuadraticMonotonic(0.0f, 1.0f, 200.0f, 2.0f, 400.0f, 256.0f, a, b, c);
	float scale = 2.0f / (c + 200.0f * (b + 200.0f * a));
	EXPECT_FLOAT_EQ(static_cast<float>(lamps[0].quadraticAttn), a * scale);
	EXPECT_FLOAT_EQ(static_cast<float>(lamps[0].linearAttn), b * scale);
	EXPECT_FLOAT_EQ(static_cast<float>(lamps[0].constantAttn), c * scale);
	EXPECT_NEAR(Brightness(lamps[0], 200.0) / lamps[0].intensity.x, 0.5, 1e-3);
}

TEST(Lamps, ASpotLightsInsideItsCone)
{
	auto lamps = Lamps(R"({ "classname" "light_spot" "origin" "0 0 0" "pitch" "-90" "_inner_cone" "30" "_cone" "45" "_light" "255 255 255 200" })");
	ASSERT_EQ(lamps.size(), 1u);
	const auto& spot = lamps[0];
	ASSERT_TRUE(spot.spot);
	auto at = [&](double degrees) {
		double r = degrees / 180.0 * 3.14159265358979;
		// from a point below and off the axis, back up to the lamp
		gmx::math::Vector3d toLamp{-std::sin(r), 0.0, std::cos(r)};
		return gmx::world::LampFalloff(spot, 100.0, toLamp);
	};
	EXPECT_NEAR(at(0.0), 1.0, 1e-9);
	EXPECT_NEAR(at(20.0), std::cos(20.0 / 180.0 * 3.14159265358979), 1e-9);
	double fringe = at(37.5);
	EXPECT_GT(fringe, 0.0);
	EXPECT_LT(fringe, std::cos(37.5 / 180.0 * 3.14159265358979));
	EXPECT_EQ(at(60.0), 0.0);
}

TEST(Lamps, ANamedLampThatStartsDarkIsLeftOut)
{
	auto lamps = Lamps(R"({ "classname" "light" "origin" "0 0 0" "_light" "255 255 255 200" "targetname" "a" "spawnflags" "1" }
{ "classname" "light" "origin" "0 0 0" "_light" "255 255 255 200" "targetname" "b" }
{ "classname" "light_dynamic" "origin" "0 0 0" "_light" "255 255 255 200" })");
	EXPECT_EQ(lamps.size(), 1u);
}

TEST(Lamps, ARoofShadesTheGroundFromALampAboveIt)
{
	auto level = gmx::level::test::MakeLevel();
	ASSERT_TRUE(level);
	// a 512 unit roof at height 200 over x and y from 0 to 512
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

	gmx::world::SkyLight dark;
	dark.sun = {};
	dark.ambient = {};
	auto ground = [&](const gmx::level::LevelLight& light, double x, double y) {
		const auto* column = level->ColumnAt(level->TileIndexOf(x), level->TileIndexOf(y));
		const auto& texture = light.columns[static_cast<std::size_t>(column - level->columns.data())];
		auto i = static_cast<int>((x - column->record.index[0] * level->TileSize()) / gmx::level::GroundTexel);
		auto j = static_cast<int>((y - column->record.index[1] * level->TileSize()) / gmx::level::GroundTexel);
		return texture.texels[static_cast<std::size_t>(j) * texture.width + i].x;
	};

	auto above = Lamps(R"({ "classname" "light" "origin" "256 256 400" "_light" "255 255 255 255" "_quadratic_attn" "1" })");
	auto lit = gmx::level::LightLevel(*level, dark, above, nullptr, 2);
	// the roof's middle is lit, the ground under it isn't, the ground beside the roof is
	EXPECT_GT(lit.meshes[0].texels[16 * 33 + 16].x, 0.1f);
	EXPECT_NEAR(ground(lit, 256, 256), 0.0f, 1e-6f);
	EXPECT_GT(ground(lit, 1024, 256), 0.0f);

	auto under = Lamps(R"({ "classname" "light" "origin" "256 256 50" "_light" "255 255 255 255" "_quadratic_attn" "1" })");
	auto below = gmx::level::LightLevel(*level, dark, under, nullptr, 2);
	EXPECT_GT(ground(below, 256, 256), 0.1f);
	// the roof's top faces away from it
	EXPECT_NEAR(below.meshes[0].texels[16 * 33 + 16].x, 0.0f, 1e-6f);
}
