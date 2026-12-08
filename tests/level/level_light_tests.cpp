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

TEST(LevelLight, MeshLightmapsComeBackFromTheStoredLump)
{
	gmxmap::Lightmaps lightmaps;
	gmxmap::Lightmap mesh;
	mesh.width = 2;
	mesh.height = 3;
	mesh.styles[0] = 0;
	mesh.luxels.assign(6, {1, 2, 3, 0});
	lightmaps.meshes.push_back(mesh);

	gmx::level::Light light;
	light.lightmaps = lightmaps;
	light.stored.lump = gmxmap::LightmapsLump;
	light.stored.data = gmxmap::WriteLightmaps(lightmaps);
	light.stored.entry.length = light.stored.data.size();
	light.stored.entry.fullLength = light.stored.data.size();

	// the first time out of lightmaps, after that read again
	for (int take = 0; take < 2; ++take)
	{
		auto meshes = light.TakeMeshLightmaps();
		ASSERT_EQ(meshes.size(), 1u);
		EXPECT_EQ(meshes[0].width, 2);
		EXPECT_EQ(meshes[0].luxels.size(), 6u);
		EXPECT_EQ(meshes[0].luxels[5].g, 2);
		EXPECT_TRUE(light.lightmaps.meshes.empty());
	}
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

TEST(LevelLight, AmbientReadsTheGroundLattice)
{
	// ground luxels every 256 units: lattice points 4096 apart, at 2048 and 6144 into a column. The ground is at -100
	auto map = gmx::level::test::MakeMap();
	auto worlds = gmxmap::RecordsOf<gmxmap::World>(map.lumps[gmxmap::WorldLump].data);
	worlds[0].groundLuxelSize = 256.0f;
	map.lumps[gmxmap::WorldLump].data = gmxmap::BytesOf(worlds);
	EXPECT_EQ(gmxmap::GroundAmbientStep(worlds[0]), 4096.0);

	gmxmap::Ambient ambient;
	ambient.cells.push_back({{-1, -1, -1}, 0, 1});
	ambient.cells.push_back({{0, -1, -1}, 1, 1});
	gmxmap::AmbientSample lit{};
	gmxmap::AmbientSample dark{};
	for (std::size_t face = 0; face < 6; ++face)
		lit.cube[face] = dark.cube[face] = {0, 0, 0, 0};
	lit.cube[4] = {128, 128, 128, 1};
	// (-2048, -2048, -52) and (2048, -2048, -52), in eighths of a unit from their cells' corners
	lit.position[0] = 6144 * 8;
	dark.position[0] = 2048 * 8;
	lit.position[1] = dark.position[1] = 6144 * 8;
	lit.position[2] = dark.position[2] = 8140 * 8;
	ambient.samples = {lit, dark};
	map.lumps[gmxmap::AmbientLump].data = gmxmap::WriteAmbient(ambient);

	auto level = gmx::level::Level::Load("test", map, LightRange::Ldr);
	ASSERT_TRUE(level) << level.error();
	// halfway between them, past the cells around either: half of each
	auto between = (*level)->AmbientAt({0.0, -2048.0, -52.0});
	ASSERT_TRUE(between);
	EXPECT_NEAR((*between)[4].x, 128.0f / 255.0f, 1e-5f);
	// nearer the lit one
	auto nearer = (*level)->AmbientAt({-1024.0, -2048.0, -52.0});
	ASSERT_TRUE(nearer);
	EXPECT_GT((*nearer)[4].x, 128.0f / 255.0f);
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
