#include "gmx/world/model_lighting.h"

#include "gmxbsplib.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstring>
#include <vector>

using namespace gmx;
using namespace gmx::world;

namespace
{
	template <class T>
	void Append(gmxbsp::Bytes& bytes, T value)
	{
		auto at = bytes.size();
		bytes.resize(at + sizeof(T));
		std::memcpy(bytes.data() + at, &value, sizeof(T));
	}

	/// face 0..5 lit with red 1.0
	gmxbsp::LeafAmbientLighting Sample(int litFace, double x)
	{
		gmxbsp::LeafAmbientLighting sample{};
		sample.cube[litFace * 4] = 1;
		sample.position[0] = x;
		return sample;
	}

	/// The plane x = 0 between leaf 0 (behind) and leaf 1 (in front). Leaf 0 has a sample lit from +x at x -10 and an
	/// unlit one at -20, leaf 1 one lit from +z, leaf 2 none and borrows leaf 1's
	gmxbsp::Map TwoLeaves()
	{
		gmxbsp::Map map;
		map.planes.push_back({{1.0, 0.0, 0.0}, 0.0, 0, 0});
		gmxbsp::Node node{};
		node.planenum = 0;
		node.children[0] = -2;
		node.children[1] = -1;
		map.nodes.push_back(node);
		gmxbsp::Model model{};
		model.headnode = 0;
		map.models.push_back(model);
		for (std::int32_t cluster : {0, 1, -1})
		{
			gmxbsp::Leaf leaf{};
			leaf.cluster = cluster;
			map.leafs.push_back(leaf);
		}
		map.leafAmbientIndex = {{2, 0}, {1, 2}, {0, 1}};
		map.leafAmbientLighting = {Sample(0, -10.0), Sample(1, -20.0), Sample(4, 10.0)};
		return map;
	}

	/// A white point light in cluster 1 with no falloff
	gmxbsp::WorldLight Lamp(double x, double y, double z, float brightness)
	{
		gmxbsp::WorldLight light{};
		light.origin[0] = x;
		light.origin[1] = y;
		light.origin[2] = z;
		for (auto& c : light.intensity)
			c = brightness;
		light.cluster = 1;
		light.type = EmitPoint;
		light.radius = 1000.0f;
		light.constantAttn = 1.0f;
		return light;
	}

	bool Everywhere(int, const math::Vector3d&)
	{
		return true;
	}
}

TEST(ModelLighting, FindsTheLeafDownTheTree)
{
	auto lighting = ModelLighting::FromMap(TwoLeaves(), false);
	EXPECT_EQ(lighting.LeafAt({-5.0, 0.0, 0.0}), 0);
	EXPECT_EQ(lighting.LeafAt({5.0, 0.0, 0.0}), 1);
	EXPECT_EQ(lighting.ClusterOf(1), 1);
}

TEST(ModelLighting, BlendsSamplesByInverseSquareDistance)
{
	auto lighting = ModelLighting::FromMap(TwoLeaves(), false);
	LightCube cube;
	ASSERT_TRUE(lighting.AmbientAt(0, {-10.0, 0.0, 0.0}, cube));
	// weights 1 and 1 / 101
	float close = 1.0f, distant = 1.0f / 101.0f;
	EXPECT_NEAR(cube.faces[0].x, close / (close + distant), 1e-6);
	EXPECT_NEAR(cube.faces[1].x, distant / (close + distant), 1e-6);
	EXPECT_EQ(cube.faces[4].x, 0.0f);
}

TEST(ModelLighting, LeafWithoutSamplesBorrows)
{
	auto lighting = ModelLighting::FromMap(TwoLeaves(), false);
	LightCube cube;
	ASSERT_TRUE(lighting.AmbientAt(2, {0.0, 0.0, 0.0}, cube));
	EXPECT_NEAR(cube.faces[4].x, 1.0f, 1e-6);
	EXPECT_EQ(cube.faces[0].x, 0.0f);
}

TEST(ModelLighting, NoSamplesAtAll)
{
	auto map = TwoLeaves();
	map.leafAmbientLighting.clear();
	LightCube cube;
	EXPECT_FALSE(ModelLighting::FromMap(map, false).AmbientAt(0, {}, cube));
}

TEST(ModelLighting, HdrWhereTheMapHasIt)
{
	auto map = TwoLeaves();
	map.leafAmbientIndexHdr = {{1, 0}, {0, 0}, {0, 0}};
	map.leafAmbientLightingHdr = {Sample(2, -10.0)};
	map.worldLights.resize(1);
	map.worldLightsHdr.resize(2);
	map.worldLightsHdr[1].origin[0] = 64.0;

	auto hdr = ModelLighting::FromMap(map, true);
	LightCube cube;
	ASSERT_TRUE(hdr.AmbientAt(0, {-10.0, 0.0, 0.0}, cube));
	EXPECT_NEAR(cube.faces[2].x, 1.0f, 1e-6);
	ASSERT_EQ(hdr.Lights().size(), 2u);
	EXPECT_EQ(hdr.Lights()[1].origin.x, 64.0);

	auto ldr = ModelLighting::FromMap(map, false);
	ASSERT_TRUE(ldr.AmbientAt(0, {-10.0, 0.0, 0.0}, cube));
	EXPECT_EQ(cube.faces[2].x, 0.0f);
	EXPECT_EQ(ldr.Lights().size(), 1u);
}

TEST(ModelLighting, TurnedCubeKeepsWhereLightComesFrom)
{
	LightCube cube;
	cube.faces[0] = {1.0f, 0.0f, 0.0f};
	cube.faces[4] = {0.0f, 0.0f, 1.0f};
	// a quarter turn takes the BSP-insert's +x to the world's +y
	auto turned = QuarterTurned(cube, 1);
	EXPECT_EQ(turned.faces[2].x, 1.0f);
	EXPECT_EQ(turned.faces[0].x, 0.0f);
	EXPECT_EQ(turned.faces[4].z, 1.0f);
	auto back = QuarterTurned(turned, -1);
	EXPECT_EQ(back.faces[0].x, 1.0f);
}

TEST(ModelLighting, PvsFromTheVisLump)
{
	auto map = TwoLeaves();
	// 9 clusters, 2 bytes a row. Cluster 0 sees 0 and 8, the rest see nothing (a run of two zero bytes)
	auto& vis = map.stock[4].data;
	Append(vis, std::int32_t{9});
	std::int32_t data = 4 + 9 * 8;
	for (int c = 0; c < 9; ++c)
	{
		Append(vis, c == 0 ? data : data + 2);
		Append(vis, std::int32_t{0});
	}
	for (std::uint8_t b : {std::uint8_t{0x01}, std::uint8_t{0x01}, std::uint8_t{0x00}, std::uint8_t{0x02}})
		Append(vis, b);

	auto lighting = ModelLighting::FromMap(map, false);
	EXPECT_TRUE(lighting.ClusterSees(0, 0));
	EXPECT_TRUE(lighting.ClusterSees(0, 8));
	EXPECT_FALSE(lighting.ClusterSees(0, 1));
	EXPECT_FALSE(lighting.ClusterSees(3, 3));
	EXPECT_TRUE(lighting.ClusterSees(-1, 5));
	EXPECT_FALSE(lighting.ClusterSees(0, -1));
}

TEST(ModelLighting, OldMapsHaveACubeALeaf)
{
	auto map = TwoLeaves();
	map.leafAmbientIndex.clear();
	map.leafAmbientLighting.clear();
	map.leafs[1].mins[0] = 0.0;
	map.leafs[1].maxs[0] = 100.0;
	std::vector<std::uint8_t> old(3 * 24, 0);
	// leaf 1 lit from -y
	old[24 + 3 * 4] = 1;

	auto lighting = ModelLighting::FromMap(map, true, old);
	LightCube cube;
	ASSERT_TRUE(lighting.AmbientAt(1, {5.0, 0.0, 0.0}, cube));
	EXPECT_NEAR(cube.faces[3].x, 1.0f, 1e-6);
	ASSERT_TRUE(lighting.AmbientAt(0, {-5.0, 0.0, 0.0}, cube));
	EXPECT_EQ(cube.faces[3].x, 0.0f);
}

TEST(ModelLighting, BrightestFourLightAModelTheRestGoInTheCube)
{
	auto map = TwoLeaves();
	map.worldLights = {Lamp(5, 0, 50, 2.0f), Lamp(5, 100, 0, 1.0f), Lamp(5, 0, 60, 3.0f), Lamp(5, 0, 70, 4.0f), Lamp(5, 0, 80, 5.0f)};
	auto lighting = ModelLighting::FromMap(map, false);
	auto state = LightModel(lighting, {5.0, 0.0, 0.0}, std::nullopt, Everywhere);
	ASSERT_EQ(state.count, 4);
	// the dimmest, from +y, went into the cube once the list was full
	EXPECT_EQ(state.locals[1], 4);
	EXPECT_NEAR(state.cube.faces[2].y, 1.0f, 1e-5);
	// the leaf's own ambient is kept
	EXPECT_NEAR(state.cube.faces[4].x, 1.0f, 1e-5);
	EXPECT_EQ(state.cube.faces[4].y, 0.0f);
}

TEST(ModelLighting, LightsThatDontReachOrHaveStylesAreLeftOut)
{
	auto map = TwoLeaves();
	map.worldLights = {Lamp(5, 0, 50, 2.0f), Lamp(5, 0, 60, 3.0f)};
	map.worldLights[1].style = 5;
	auto lighting = ModelLighting::FromMap(map, false);
	Sun sun{{0.0f, 0.0f, -1.0f}, {1.0f, 1.0f, 1.0f}};

	auto open = LightModel(lighting, {5.0, 0.0, 0.0}, sun, Everywhere);
	ASSERT_EQ(open.count, 2);
	EXPECT_EQ(open.locals[0], 0);
	EXPECT_EQ(open.locals[1], SunLight);

	auto shaded = LightModel(lighting, {5.0, 0.0, 0.0}, sun, [](int light, const math::Vector3d&) { return light != SunLight; });
	ASSERT_EQ(shaded.count, 1);
	EXPECT_EQ(shaded.locals[0], 0);
	EXPECT_EQ(shaded.cube.faces[4].y, 0.0f);
}

