#include "gmx/world/island_mesh.h"

#include "gmxbsplib.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <string>

using namespace gmx;
using namespace gmx::world;

namespace
{
	/// GMX_MAPS_DIR: a folder holding gm_bigcity.bsp
	std::optional<std::filesystem::path> BigCity()
	{
		char* folder = nullptr;
		std::size_t size = 0;
		if (_dupenv_s(&folder, &size, "GMX_MAPS_DIR") != 0 || !folder)
			return std::nullopt;
		std::filesystem::path path = std::filesystem::path(folder) / "gm_bigcity.bsp";
		std::free(folder);
		if (!std::filesystem::exists(path))
			return std::nullopt;
		return path;
	}
}

TEST(IslandMesh, BigCityFacesBatchesAndPages)
{
	auto path = BigCity();
	if (!path)
		GTEST_SKIP() << "GMX_MAPS_DIR isn't set or has no gm_bigcity.bsp";
	gmxbsp::Map map;
	std::string error;
	ASSERT_TRUE(gmxbsp::Load(path->string().c_str(), map, &error, {.skipUnwidened = true})) << error;

	for (bool hdr : {false, true})
	{
		auto mesh = BuildIslandMesh(map, {.hdr = hdr});
		ASSERT_TRUE(mesh) << mesh.error();
		EXPECT_GT(mesh->faces, 20000u);
		ASSERT_EQ(mesh->pages.size(), 1u);
		EXPECT_LE(mesh->pages[0].width, 4096);
		EXPECT_LE(mesh->pages[0].height, mesh->pages[0].width);
		bool lit = false;
		for (const auto& page : mesh->pages)
		{
			for (const auto& texel : page.texels)
				lit = lit || texel.x > 0.0f;
		}
		EXPECT_TRUE(lit);
		for (const auto& batch : mesh->batches)
		{
			ASSERT_FALSE(batch.material.empty());
			ASSERT_LT(batch.page, static_cast<int>(mesh->pages.size()));
			ASSERT_EQ(batch.indices.size() % 3, 0u);
			for (auto index : batch.indices)
				ASSERT_LT(index, batch.vertices.size());
			for (const auto& vertex : batch.vertices)
			{
				ASSERT_GE(vertex.lightmap[0], 0.0f);
				ASSERT_LE(vertex.lightmap[0], 1.0f);
				ASSERT_GE(vertex.lightmap[1], 0.0f);
				ASSERT_LE(vertex.lightmap[1], 1.0f);
				// the 3D skybox room is above the city's nodraw ceiling at 3136
				ASSERT_LT(vertex.position.z, 3137.0f) << batch.material;
			}
		}
	}
}

TEST(IslandMesh, LightmapsPastTheLargestPageGoOnSeveral)
{
	auto path = BigCity();
	if (!path)
		GTEST_SKIP() << "GMX_MAPS_DIR isn't set or has no gm_bigcity.bsp";
	gmxbsp::Map map;
	std::string error;
	ASSERT_TRUE(gmxbsp::Load(path->string().c_str(), map, &error, {.skipUnwidened = true})) << error;

	auto mesh = BuildIslandMesh(map, {.maxPageSize = 1024});
	ASSERT_TRUE(mesh) << mesh.error();
	EXPECT_GT(mesh->pages.size(), 1u);
	for (const auto& page : mesh->pages)
	{
		EXPECT_EQ(page.width, 1024);
		EXPECT_EQ(page.height, 1024);
	}
}

TEST(IslandMesh, FarMeshIsFewColouredBatches)
{
	auto path = BigCity();
	if (!path)
		GTEST_SKIP() << "GMX_MAPS_DIR isn't set or has no gm_bigcity.bsp";
	gmxbsp::Map map;
	std::string error;
	ASSERT_TRUE(gmxbsp::Load(path->string().c_str(), map, &error, {.skipUnwidened = true})) << error;

	auto mesh = BuildIslandMesh(map);
	ASSERT_TRUE(mesh) << mesh.error();
	std::vector<bool> drawn(mesh->batches.size(), true);
	auto distant = FarMeshOf(*mesh, drawn, "debug/debugvertexcolor");
	std::size_t vertices = 0;
	for (const auto& batch : mesh->batches)
		vertices += batch.vertices.size();
	std::size_t farVertices = 0;
	bool coloured = false;
	ASSERT_LE(distant.batches.size(), 4u);
	for (const auto& batch : distant.batches)
	{
		EXPECT_EQ(batch.material, "debug/debugvertexcolor");
		EXPECT_LE(batch.vertices.size(), 65535u);
		farVertices += batch.vertices.size();
		for (auto index : batch.indices)
			ASSERT_LT(index, batch.vertices.size());
		for (const auto& vertex : batch.vertices)
			coloured = coloured || (vertex.color != 0xffffffffu && (vertex.color & 0xffffffu) != 0u);
	}
	EXPECT_EQ(farVertices, vertices);
	EXPECT_TRUE(coloured);
}
