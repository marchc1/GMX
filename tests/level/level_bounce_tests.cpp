#include "gmx/level/level_bounce.h"
#include "level/test_level.h"

#include <gtest/gtest.h>

#include <algorithm>

namespace
{
	using gmx::level::test::AddQuad;

	/// The test level with a box from 0 to 512 on x, y and z, its six faces facing in, charted 16 units a luxel, of a
	/// material reflecting that much
	std::shared_ptr<gmx::level::Level> BoxLevel(float reflectivity)
	{
		auto level = gmx::level::test::MakeLevel();
		if (!level)
			return nullptr;
		std::fill(std::begin(level->materials[0].reflectivity), std::end(level->materials[0].reflectivity), reflectivity);
		AddQuad(*level, {{{0, 0, 0}, {0, 512, 0}, {0, 512, 512}, {0, 0, 512}}}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 33, 33);
		AddQuad(*level, {{{512, 0, 0}, {512, 512, 0}, {512, 512, 512}, {512, 0, 512}}}, {-1, 0, 0}, {0, 1, 0}, {0, 0, 1}, 33, 33);
		AddQuad(*level, {{{0, 0, 0}, {512, 0, 0}, {512, 0, 512}, {0, 0, 512}}}, {0, 1, 0}, {1, 0, 0}, {0, 0, 1}, 33, 33);
		AddQuad(*level, {{{0, 512, 0}, {512, 512, 0}, {512, 512, 512}, {0, 512, 512}}}, {0, -1, 0}, {1, 0, 0}, {0, 0, 1}, 33, 33);
		AddQuad(*level, {{{0, 0, 0}, {512, 0, 0}, {512, 512, 0}, {0, 512, 0}}}, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 33, 33);
		AddQuad(*level, {{{0, 0, 512}, {512, 0, 512}, {512, 512, 512}, {0, 512, 512}}}, {0, 0, -1}, {1, 0, 0}, {0, 1, 0}, 33, 33);
		return level;
	}

	/// The mesh charts all at value, as if that were their direct light, and the ground dark
	gmx::level::LevelLight Lit(const gmx::level::Level& level, float value)
	{
		gmx::level::LevelLight light;
		for (const auto& mesh : level.meshes)
		{
			gmx::level::LightTexture texture{mesh.chartWidth, mesh.chartHeight};
			texture.texels.assign(static_cast<std::size_t>(texture.width) * texture.height, {value, value, value});
			light.meshes.push_back(std::move(texture));
		}
		auto n = static_cast<int>(level.TileSize() / gmx::level::GroundTexel) + 1;
		for (std::size_t c = 0; c < level.columns.size(); ++c)
			light.columns.push_back({n, n, std::vector<gmx::math::Vector3f>(static_cast<std::size_t>(n) * n)});
		return light;
	}

	float Mean(const gmx::level::LightTexture& texture)
	{
		double sum = 0.0;
		for (const auto& texel : texture.texels)
			sum += texel.x;
		return static_cast<float>(sum / texture.texels.size());
	}
}

TEST(LevelBounce, LightInAClosedBoxBouncesAsTheSeriesOfReflectivity)
{
	auto level = BoxLevel(0.5f);
	ASSERT_TRUE(level);
	auto light = Lit(*level, 1.0f);
	gmx::level::AddBouncedLight(*level, light, 4);
	// all of a face's light falls on the other faces, so each bounce brings back half of the one before
	double expected = 0.0, term = 1.0;
	for (int bounce = 0; bounce <= gmx::level::BounceCount; ++bounce, term *= 0.5)
		expected += term;
	for (std::size_t m = 0; m < level->meshes.size(); ++m)
	{
		const auto& texels = light.meshes[m].texels;
		EXPECT_NEAR(Mean(light.meshes[m]), expected, expected * 0.03) << "face " << m;
		auto [low, high] = std::minmax_element(texels.begin(), texels.end(), [](const auto& a, const auto& b) { return a.x < b.x; });
		EXPECT_GT(low->x, expected * 0.85) << "face " << m;
		EXPECT_LT(high->x, expected * 1.15) << "face " << m;
	}
}

TEST(LevelBounce, AModelInTheBoxTakesWhatTheWallsGiveOff)
{
	auto level = BoxLevel(0.5f);
	ASSERT_TRUE(level);
	auto light = Lit(*level, 1.0f);
	gmx::level::AddBouncedLight(*level, light, 4);
	double walls = 0.0, term = 1.0;
	for (int bounce = 0; bounce <= gmx::level::BounceCount; ++bounce, term *= 0.5)
		walls += term;
	gmx::world::LightCube cube;
	light.probes.AddTo({256.0, 256.0, 256.0}, cube);
	for (std::size_t face = 0; face < 6; ++face)
		EXPECT_NEAR(cube.faces[face].x, 0.5 * walls, 0.5 * walls * 0.05) << "face " << face;
}

TEST(LevelBounce, AModelOnARoofTakesItsLightFromBelowOnly)
{
	auto level = gmx::level::test::MakeLevel();
	ASSERT_TRUE(level);
	std::fill(std::begin(level->materials[0].reflectivity), std::end(level->materials[0].reflectivity), 0.5f);
	AddQuad(*level, {{{0, 0, 200}, {512, 0, 200}, {512, 512, 200}, {0, 512, 200}}}, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 33, 33);
	auto light = Lit(*level, 1.0f);
	gmx::level::AddBouncedLight(*level, light, 2);
	gmx::world::LightCube cube;
	light.probes.AddTo({256.0, 256.0, 260.0}, cube);
	// faces 4 and 5 are up and down
	EXPECT_GT(cube.faces[5].x, 0.2f);
	EXPECT_FLOAT_EQ(cube.faces[4].x, 0.0f);
}

TEST(LevelBounce, ARoofUnderOpenSkyGetsNothingBack)
{
	auto level = gmx::level::test::MakeLevel();
	ASSERT_TRUE(level);
	std::fill(std::begin(level->materials[0].reflectivity), std::end(level->materials[0].reflectivity), 0.5f);
	AddQuad(*level, {{{0, 0, 200}, {512, 0, 200}, {512, 512, 200}, {0, 512, 200}}}, {0, 0, 1}, {1, 0, 0}, {0, 1, 0}, 33, 33);
	auto light = Lit(*level, 1.0f);
	gmx::level::AddBouncedLight(*level, light, 2);
	for (const auto& texel : light.meshes[0].texels)
		EXPECT_FLOAT_EQ(texel.x, 1.0f);
	// under the roof the ground sees only its back
	for (const auto& texture : light.columns)
		for (const auto& texel : texture.texels)
			EXPECT_FLOAT_EQ(texel.x, 0.0f);
}

TEST(LevelBounce, OnlyTheBouncingPartBounces)
{
	auto level = BoxLevel(0.5f);
	ASSERT_TRUE(level);
	auto light = Lit(*level, 1.0f);
	for (auto& texture : light.meshes)
		texture.bouncing.assign(texture.texels.size(), {0.25f, 0.25f, 0.25f});
	gmx::level::AddBouncedLight(*level, light, 4);
	double bounced = 0.0, term = 0.5;
	for (int bounce = 1; bounce <= gmx::level::BounceCount; ++bounce, term *= 0.5)
		bounced += term;
	for (std::size_t m = 0; m < level->meshes.size(); ++m)
		EXPECT_NEAR(Mean(light.meshes[m]), 1.0 + 0.25 * bounced, 0.25 * bounced * 0.05) << "face " << m;
}

TEST(LevelBounce, ALitFloorLightsTheCeiling)
{
	auto level = BoxLevel(0.5f);
	ASSERT_TRUE(level);
	auto light = Lit(*level, 0.0f);
	for (auto& texel : light.meshes[4].texels)
		texel = {1.0f, 1.0f, 1.0f};
	gmx::level::AddBouncedLight(*level, light, 4);
	// the floor fills about a fifth of what the ceiling sees, and gives back half of its light
	float ceiling = Mean(light.meshes[5]);
	EXPECT_GT(ceiling, 0.08f);
	EXPECT_LT(ceiling, 0.2f);
	EXPECT_GT(Mean(light.meshes[0]), 0.05f);
	EXPECT_GE(Mean(light.meshes[4]), 1.0f);
}
