#include "gmx/world/boxes.h"
#include "gmx/world/bsp_insert_mesh.h"
#include "gmx/world/chunk_compiler.h"
#include "gmx/world/generator_registry.h"
#include "gmx/world/relight.h"

#include "gmxbsplib.h"

#include <gtest/gtest.h>

#include <atomic>

using namespace gmx;
using namespace gmx::world;

namespace
{
	/// Grass on top, nodraw around, from (x, y) to (x + 8192, y + 8192), z -16384 to -12800
	Brush GroundSlab(double x, double y)
	{
		BrushSide top;
		top.material = "gm_construct/flatgrass";
		top.u = {{0.7071, 0.7071, 0.0}, 256.0, 0.25};
		top.v = {{0.7071, -0.7071, 0.0}, 256.0, 0.25};
		return BoxBrush({{x, y, -16384.0}, {x + 8192.0, y + 8192.0, -12800.0}}, top, "tools/toolsnodraw");
	}

	SkyLight Noon()
	{
		SkyLight sky;
		sky.direction = {0.0, 0.0, -1.0};
		sky.sun = {200.0, 200.0, 200.0};
		sky.ambient = {50.0, 60.0, 80.0};
		return sky;
	}
}

TEST(ChunkCompiler, GroundIsOneBrushAndItsTopFace)
{
	math::Vector3d origin{8192.0 * 1000000.0, -8192.0, -16384.0};
	ChunkContent content;
	content.brushes = {GroundSlab(origin.x, origin.y)};
	auto sky = Noon();
	auto compiled = CompileChunk(content, origin, &sky);
	ASSERT_TRUE(compiled) << compiled.error();

	gmxbsp::Map map;
	std::string error;
	ASSERT_TRUE(gmxbsp::LoadMemory(compiled->bsp.data(), compiled->bsp.size(), map, &error)) << error;
	EXPECT_FALSE(map.loadedGmx);
	ASSERT_EQ(map.faces.size(), 1u);
	ASSERT_EQ(map.models.size(), 1u);
	// in the chunk's own coordinates
	EXPECT_EQ(map.models[0].mins[0], 0.0);
	EXPECT_EQ(map.models[0].maxs[0], 8192.0);
	EXPECT_EQ(map.models[0].maxs[2], 3584.0);
	EXPECT_EQ(map.stock[18].data.size(), 12u);
	EXPECT_EQ(map.leafBrushes.size(), 1u);
	// the top only, its lightmap a luxel every 128 units
	EXPECT_EQ(map.faces[0].numedges, 4);
	EXPECT_GE(map.faces[0].lightmapSize[0], 64);

	auto mesh = BuildBspInsertMesh(map);
	ASSERT_TRUE(mesh) << mesh.error();
	EXPECT_EQ(mesh->faces, 1u);
	ASSERT_EQ(mesh->pages.size(), 1u);
	// open ground light, as vrad would bake it
	auto light = OpenGroundLight(sky, {0.0, 0.0, 1.0});
	const auto& lightmap = mesh->lightmaps.at(0);
	const auto& texel = mesh->pages[0].texels.at(static_cast<std::size_t>(lightmap.y) * mesh->pages[0].width + lightmap.x);
	EXPECT_NEAR(texel.x, light.x, light.x * 0.01);

	BspInsertRelighter relighter(map, *mesh, false);
	std::atomic<bool> stop{false};
	auto lit = relighter.Light(sky, CoarseRelight, 1, stop);
	ASSERT_TRUE(lit);
}

TEST(ChunkCompiler, SeaIsWaterWithItsSurfaceBothWays)
{
	KeyValues settings;
	settings.pairs = {{"material", "nature/water_coast01"}, {"underside", "nature/water_coast01_beneath"}, {"height", "-100"},
		{"depth", "1000"}};
	auto sea = BuiltInGenerators().Make("sea", settings, {});
	ASSERT_TRUE(sea) << sea.error();
	ChunkRequest request;
	request.bounds = {{0.0, 0.0, -8192.0}, {8192.0, 8192.0, 0.0}};
	ChunkContent content;
	(*sea)->Generate(request, {}, {}, content);
	ASSERT_EQ(content.brushes.size(), 1u);
	EXPECT_EQ(content.brushes[0].contents, ContentsWater);
	// above it, nothing
	ChunkContent above;
	request.bounds = {{0.0, 0.0, 0.0}, {8192.0, 8192.0, 8192.0}};
	(*sea)->Generate(request, {}, {}, above);
	EXPECT_TRUE(above.brushes.empty());

	auto compiled = CompileChunk(content, {0.0, 0.0, -8192.0}, nullptr);
	ASSERT_TRUE(compiled) << compiled.error();
	gmxbsp::Map map;
	std::string error;
	ASSERT_TRUE(gmxbsp::LoadMemory(compiled->bsp.data(), compiled->bsp.size(), map, &error)) << error;
	// its top, up and down, unlit
	ASSERT_EQ(map.faces.size(), 2u);
	for (const auto& face : map.faces)
	{
		EXPECT_EQ(face.lightofs, -1);
		EXPECT_TRUE(map.texinfo[static_cast<std::size_t>(face.texinfo)].flags & 0x8);
	}
	ASSERT_EQ(map.leafWaterData.size(), 1u);
	EXPECT_EQ(map.leafWaterData[0].surfaceZ, 8092.0);
	EXPECT_EQ(map.leafWaterData[0].minZ, 7092.0);
	auto water = WaterOf(map);
	ASSERT_EQ(water.size(), 1u);
	EXPECT_EQ(water[0].material, "nature/water_coast01");
}

TEST(ChunkCompiler, SameContentSameBytes)
{
	ChunkContent a;
	a.brushes = {GroundSlab(0.0, 0.0)};
	auto first = CompileChunk(a, {0.0, 0.0, -16384.0}, nullptr);
	auto second = CompileChunk(a, {0.0, 0.0, -16384.0}, nullptr);
	ASSERT_TRUE(first && second);
	EXPECT_EQ(first->hash, second->hash);
	EXPECT_FALSE(CompileChunk({}, {}, nullptr));
}
