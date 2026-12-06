#include "level/test_level.h"

#include <gtest/gtest.h>

namespace
{
	using gmx::level::LightRange;

	/// MakeMap's four columns lit flat in LDR, one ambient sample at (100, 100, 0) and one world light
	gmxmap::Map LitMap(std::size_t columns = 4)
	{
		auto map = gmx::level::test::MakeMap();
		gmxmap::Lightmaps lightmaps;
		for (std::size_t c = 0; c < columns; ++c)
		{
			gmxmap::Lightmap lightmap;
			lightmap.width = lightmap.height = 8192 / 32 + 1;
			lightmap.styles[0] = 0;
			lightmap.luxels.assign(static_cast<std::size_t>(lightmap.width) * lightmap.height, {255, 0, 0, 0});
			lightmaps.columns.push_back(lightmap);
		}
		map.lumps[gmxmap::LightmapsLump].data = gmxmap::WriteLightmaps(lightmaps);

		gmxmap::Ambient ambient;
		ambient.cells.push_back({{0, 0, 0}, 0, 1});
		gmxmap::AmbientSample sample{};
		// 100 units into the tile, in 1/65536ths of it
		sample.position[0] = sample.position[1] = 800;
		for (auto& face : sample.cube)
			face = {0, 0, 0, 0};
		// +z: 128 / 255, times 2
		sample.cube[4] = {128, 128, 128, 1};
		ambient.samples.push_back(sample);
		map.lumps[gmxmap::AmbientLump].data = gmxmap::WriteAmbient(ambient);

		gmxmap::WorldLight light{};
		light.type = 1;
		map.lumps[gmxmap::WorldLightsLump].data = gmxmap::BytesOf(std::vector<gmxmap::WorldLight>{light});
		return map;
	}
}

TEST(LevelLight, LoadsTheRangeAskedFor)
{
	auto ldr = gmx::level::Level::Load("test", LitMap(), LightRange::Ldr);
	ASSERT_TRUE(ldr) << ldr.error();
	EXPECT_TRUE((*ldr)->light.Baked());
	EXPECT_EQ((*ldr)->light.lightmaps.columns.size(), 4u);
	EXPECT_EQ((*ldr)->light.worldLights.size(), 1u);

	// the map has no HDR light, and nothing reads light by default
	auto hdr = gmx::level::Level::Load("test", LitMap(), LightRange::Hdr);
	ASSERT_TRUE(hdr) << hdr.error();
	EXPECT_FALSE((*hdr)->light.Baked());
	auto none = gmx::level::Level::Load("test", LitMap());
	ASSERT_TRUE(none) << none.error();
	EXPECT_FALSE((*none)->light.Baked());
	EXPECT_FALSE((*none)->AmbientAt({100.0, 100.0, 0.0}));
}

TEST(LevelLight, LightmapsMustMatchTheColumns)
{
	EXPECT_FALSE(gmx::level::Level::Load("test", LitMap(3), LightRange::Ldr));
}

TEST(LevelLight, AmbientNearASampleIsItsCube)
{
	auto level = gmx::level::Level::Load("test", LitMap(), LightRange::Ldr);
	ASSERT_TRUE(level) << level.error();
	auto cube = (*level)->AmbientAt({120.0, 90.0, 10.0});
	ASSERT_TRUE(cube);
	EXPECT_NEAR((*cube)[4].x, 256.0f / 255.0f, 1e-5f);
	EXPECT_EQ((*cube)[0].x, 0.0f);
	// past the cells around it
	EXPECT_FALSE((*level)->AmbientAt({5000.0, 5000.0, 0.0}));
}

TEST(LevelLight, LoadsLeaveTheOtherRangeUnread)
{
	auto ldr = gmx::level::UnreadLightLumps(LightRange::Ldr);
	EXPECT_FALSE(ldr[gmxmap::LightmapsLump]);
	EXPECT_TRUE(ldr[gmxmap::LightmapsHdrLump]);
	EXPECT_TRUE(ldr[gmxmap::WorldLightsHdrLump]);
	auto none = gmx::level::UnreadLightLumps(LightRange::None);
	EXPECT_TRUE(none[gmxmap::AmbientLump]);
	EXPECT_FALSE(none[gmxmap::WorldLump]);
}
