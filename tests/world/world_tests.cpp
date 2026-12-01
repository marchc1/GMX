#include "gmx/world/flat_ground.h"
#include "gmx/world/keyvalue_text.h"
#include "gmx/world/sky_light.h"
#include "gmx/world/world.h"

#include "gmxbsplib.h"

#include <gtest/gtest.h>

#include <cstring>
#include <string_view>

using namespace gmx;
using namespace gmx::world;

namespace
{
	gmxbsp::Bytes Text(std::string_view text)
	{
		gmxbsp::Bytes bytes(text.begin(), text.end());
		bytes.push_back(0);
		return bytes;
	}

	// gm_flatgrass's
	constexpr std::string_view FlatgrassSun = R"({
"origin" "880 -526.095 -12272"
"SunSpreadAngle" "5"
"pitch" "-60"
"angles" "0 242 0"
"_lightscaleHDR" "1"
"_lightHDR" "248 244 237 250"
"_light" "248 244 237 250"
"_AmbientScaleHDR" "1"
"_ambientHDR" "190 209 216 150"
"_ambient" "190 209 216 150"
"classname" "light_environment"
}
)";

	FlatGround Flat(double height)
	{
		return FlatGround(GroundSurface{height, "gm_construct/flatgrass"});
	}
}

TEST(KeyValueText, ReadsBlocksInOrder)
{
	auto blocks = ParseKeyValueBlocks("{\n\"classname\" \"a\"\n\"height\" \"-12800\"\n}\n{\n\"classname\" \"b\"\n}\n");
	ASSERT_EQ(blocks.size(), 2u);
	EXPECT_EQ(blocks[0].Get("classname"), "a");
	EXPECT_EQ(blocks[0].Number("height"), -12800.0);
	EXPECT_EQ(blocks[1].Get("classname"), "b");
	EXPECT_FALSE(blocks[1].Get("height"));
}

TEST(KeyValueText, NumbersSkipBrackets)
{
	auto numbers = NumbersIn("[0.7071 -0.7071 0 256] 0.25");
	ASSERT_EQ(numbers.size(), 5u);
	EXPECT_DOUBLE_EQ(numbers[1], -0.7071);
	EXPECT_DOUBLE_EQ(numbers[3], 256.0);
	EXPECT_DOUBLE_EQ(numbers[4], 0.25);
}

TEST(TextureAxis, ParsesHammersForm)
{
	auto axis = TextureAxis::Parse("[0.7071 0.7071 0 256] 0.25");
	ASSERT_TRUE(axis);
	EXPECT_DOUBLE_EQ(axis->At({128.0, 0.0, 0.0}), 0.7071 * 128.0 / 0.25 + 256.0);
	EXPECT_FALSE(TextureAxis::Parse("[1 0 0] 0.25"));
	EXPECT_FALSE(TextureAxis::Parse("[1 0 0 0] 0"));
}

TEST(FlatGround, FallingBoxStopsShortOfTheGround)
{
	auto ground = Flat(-12800.0);
	// a player's hull, 36 units half height, dropping 100 units onto the ground from 64 above
	auto hit = ground.Trace({0.0, 0.0, -12800.0 + 36.0 + 64.0}, {0.0, 0.0, -100.0}, {16.0, 16.0, 36.0});
	EXPECT_FALSE(hit.startSolid);
	EXPECT_NEAR(hit.fraction, (64.0 - 0.03125) / 100.0, 1e-12);
	EXPECT_EQ(hit.normal, (math::Vector3d{0.0, 0.0, 1.0}));
	EXPECT_EQ(hit.distance, -12800.0);
}

TEST(FlatGround, SameFarOut)
{
	auto ground = Flat(-12800.0);
	auto near = ground.Trace({0.0, 0.0, -12700.0}, {0.0, 0.0, -200.0}, {});
	auto far = ground.Trace({8589934592.0, -4294967296.0, -12700.0}, {0.0, 0.0, -200.0}, {});
	EXPECT_EQ(near.fraction, far.fraction);
}

TEST(FlatGround, ParallelAndRisingTracesMiss)
{
	auto ground = Flat(0.0);
	EXPECT_EQ(ground.Trace({0.0, 0.0, 10.0}, {500.0, 0.0, 0.0}, {16.0, 16.0, 0.0}).fraction, 1.0);
	EXPECT_EQ(ground.Trace({0.0, 0.0, 10.0}, {0.0, 0.0, 50.0}, {}).fraction, 1.0);
}

TEST(FlatGround, InsideIsSolid)
{
	auto ground = Flat(0.0);
	auto buried = ground.Trace({0.0, 0.0, -5.0}, {0.0, 0.0, -10.0}, {});
	EXPECT_TRUE(buried.startSolid);
	EXPECT_TRUE(buried.allSolid);
	EXPECT_EQ(buried.fraction, 0.0);
	auto leaving = ground.Trace({0.0, 0.0, -5.0}, {0.0, 0.0, 20.0}, {});
	EXPECT_TRUE(leaving.startSolid);
	EXPECT_FALSE(leaving.allSolid);
	EXPECT_TRUE(ground.Solid({0.0, 0.0, -0.5}));
	EXPECT_FALSE(ground.Solid({0.0, 0.0, 0.5}));
}

TEST(SkyLight, OpenGroundMatchesWhatVradBaked)
{
	auto entities = ParseKeyValueBlocks(FlatgrassSun);
	auto sky = SkyLightOf(entities, true);
	ASSERT_TRUE(sky);
	// vrad baked (282, 292, 288) / 255 into open grass on the compiled map: RGBE keeps 8 bits of each
	auto light = OpenGroundLight(*sky, {0.0, 0.0, 1.0}) * 255.0;
	EXPECT_NEAR(light.x, 282.0, 1.5);
	EXPECT_NEAR(light.y, 292.0, 1.5);
	EXPECT_NEAR(light.z, 288.0, 1.5);
}

TEST(SkyLight, NoAmbientIsHalfTheSun)
{
	auto entities = ParseKeyValueBlocks("{\n\"classname\" \"light_environment\"\n\"pitch\" \"-90\"\n\"_light\" \"255 255 255 200\"\n}\n");
	auto sky = SkyLightOf(entities, false);
	ASSERT_TRUE(sky);
	EXPECT_NEAR(sky->ambient.x, sky->sun.x * 0.5, 1e-9);
	EXPECT_NEAR(sky->direction.z, -1.0, 1e-9);
}

TEST(World, FlatWorldFromItsLump)
{
	gmxbsp::Map map;
	map.gmxLumps[WorldLump].data = Text(
		"{\n\"classname\" \"gmx_world\"\n}\n"
		"{\n\"generator\" \"flat\"\n\"height\" \"-12800\"\n\"material\" \"gm_construct/flatgrass\"\n"
		"\"uaxis\" \"[0.7071 0.7071 0 256] 0.25\"\n\"classname\" \"gmx_layer\"\n}\n");
	map.stock[0].data = Text(FlatgrassSun);
	auto world = WorldOf("gmx_test", map, nullptr);
	ASSERT_TRUE(world) << world.error();
	ASSERT_EQ((*world)->layers.size(), 1u);
	EXPECT_EQ((*world)->layers[0].name, "layer1");
	EXPECT_EQ((*world)->chunkSize, 8192.0);
	ASSERT_TRUE((*world)->ground);
	auto surface = (*world)->ground->SurfaceIn({-1.0, -1.0, -20000.0}, {1.0, 1.0, 0.0});
	ASSERT_TRUE(surface);
	EXPECT_EQ(surface->height, -12800.0);
	EXPECT_EQ(surface->u.shift, 256.0);
	EXPECT_TRUE((*world)->skyHdr);
}

TEST(World, BrushworkIsTheFirstLayerAndClearsNoGround)
{
	struct Catalog final : BspInsertCatalog
	{
		std::expected<partition::Bounds, std::string> BoundsOf(std::string_view map) const override
		{
			if (map != "gmx_test.brushwork")
				return std::unexpected("unknown");
			return partition::Bounds{{-1000.0, -1000.0, -13000.0}, {1000.0, 1000.0, -12000.0}};
		}
	} catalog;
	gmxbsp::Map map;
	map.gmxLumps[WorldLump].data = Text(
		"{\n\"classname\" \"gmx_world\"\n}\n"
		"{\n\"generator\" \"flat\"\n\"height\" \"-12800\"\n\"material\" \"gm_construct/flatgrass\"\n\"classname\" \"gmx_layer\"\n}\n");
	map.gmxLumps[BrushworkLump].data = Text("not read here");
	auto world = WorldOf("gmx_test", map, &catalog);
	ASSERT_TRUE(world) << world.error();
	ASSERT_EQ((*world)->layers.size(), 2u);
	EXPECT_EQ((*world)->layers[0].name, "brushwork");
	EXPECT_EQ((*world)->groundLayer, 1u);

	ChunkRequest request;
	request.bounds = {{-500.0, -500.0, -13000.0}, {500.0, 500.0, -12000.0}};
	ChunkContent content;
	(*world)->layers[0].generator->Generate(request, {}, {}, content);
	ASSERT_EQ(content.bspInserts.size(), 1u);
	EXPECT_EQ(content.bspInserts[0].map, "gmx_test.brushwork");
	EXPECT_FALSE(GroundCleared(**world, {0.0, 0.0, -12800.0}));
}

TEST(World, UnknownGeneratorIsRefused)
{
	gmxbsp::Map map;
	map.gmxLumps[WorldLump].data =
		Text("{\n\"classname\" \"gmx_world\"\n}\n{\n\"generator\" \"mountains\"\n\"classname\" \"gmx_layer\"\n}\n");
	auto world = WorldOf("gmx_test", map, nullptr);
	ASSERT_FALSE(world);
	EXPECT_NE(world.error().find("mountains"), std::string::npos);
}

TEST(SkyLight, OpenGroundAmbientIsSkyAboveGroundBelow)
{
	SkyLight sky;
	sky.direction = {0.0, 0.0, -1.0};
	sky.sun = {255.0, 255.0, 255.0};
	sky.ambient = {51.0, 102.0, 255.0};
	auto cube = OpenGroundAmbient(sky, 0.25);
	EXPECT_NEAR(cube[4].z, 1.0, 1e-9);
	// the ground: sun and sky on it, a quarter reflected
	EXPECT_NEAR(cube[5].z, 0.5, 1e-9);
	EXPECT_NEAR(cube[0].z, 0.75, 1e-9);
	EXPECT_NEAR(cube[0].x, (0.2 + 0.3) * 0.5, 1e-9);
}

TEST(SkyLight, SunSpreadIsItsSine)
{
	auto entities = ParseKeyValueBlocks("{\n\"classname\" \"light_environment\"\n\"SunSpreadAngle\" \"30\"\n\"_light\" \"255 255 255 200\"\n}\n");
	auto sky = SkyLightOf(entities, false);
	ASSERT_TRUE(sky);
	EXPECT_NEAR(sky->sunSpread, 0.5, 1e-9);
}
