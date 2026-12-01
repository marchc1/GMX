#include "gmx/world/bsp_insert_mesh.h"

#include "gmxbsplib.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>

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

	/// One 256 square face facing up at z 0, made a power 2 displacement starting at its (256, 256) corner. The middle
	/// vertex is raised 32, vertex n has alpha n * 10, and its 9x9 lightmap is lit
	gmxbsp::Map OneDisplacement()
	{
		gmxbsp::Map map;
		map.planes.push_back({{0.0, 0.0, 1.0}, 0.0, 2, 0});
		// clockwise seen from above
		for (auto [x, y] : std::array<std::pair<double, double>, 4>{{{0.0, 0.0}, {0.0, 256.0}, {256.0, 256.0}, {256.0, 0.0}}})
			map.vertexes.push_back({{x, y, 0.0}});
		map.edges = {{0, 0}, {0, 1}, {1, 2}, {2, 3}, {3, 0}};
		for (std::int32_t edge = 1; edge <= 4; ++edge)
			Append(map.stock[13].data, edge);

		gmxbsp::TexInfo texinfo{};
		texinfo.textureVecs[0][0] = 0.25;
		texinfo.textureVecs[1][1] = -0.25;
		texinfo.lightmapVecs[0][0] = 1.0 / 32.0;
		texinfo.lightmapVecs[1][1] = -1.0 / 32.0;
		map.texinfo.push_back(texinfo);
		auto& texdata = map.stock[2].data;
		for (float reflectivity : {0.5f, 0.5f, 0.5f})
			Append(texdata, reflectivity);
		for (std::int32_t value : {0, 512, 512, 512, 512})
			Append(texdata, value);
		Append(map.stock[44].data, std::int32_t{0});
		for (char c : std::string_view("dev/blend\0", 10))
			Append(map.stock[43].data, c);

		gmxbsp::Face face{};
		face.numedges = 4;
		face.dispinfo = 0;
		face.styles[0] = 0;
		face.styles[1] = face.styles[2] = face.styles[3] = 255;
		face.lightmapSize[0] = 8;
		face.lightmapSize[1] = 8;
		map.faces.push_back(face);
		for (int texel = 0; texel < 81; ++texel)
		{
			for (std::uint8_t channel : std::array<std::uint8_t, 4>{128, 128, 128, 0})
				Append(map.stock[8].data, channel);
		}

		gmxbsp::DispInfo disp{};
		disp.startPosition[0] = 256.0;
		disp.startPosition[1] = 256.0;
		disp.power = 2;
		map.dispInfo.push_back(disp);
		for (int n = 0; n < 25; ++n)
		{
			for (float value : {0.0f, 0.0f, 1.0f, n == 12 ? 32.0f : 0.0f, n * 10.0f})
				Append(map.stock[33].data, value);
		}

		gmxbsp::Model world{};
		world.headnode = -1;
		world.numfaces = 1;
		map.models.push_back(world);
		map.leafs.push_back({});
		return map;
	}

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

TEST(BspInsertMesh, BigCityFacesBatchesAndPages)
{
	auto path = BigCity();
	if (!path)
		GTEST_SKIP() << "GMX_MAPS_DIR isn't set or has no gm_bigcity.bsp";
	gmxbsp::Map map;
	std::string error;
	ASSERT_TRUE(gmxbsp::Load(path->string().c_str(), map, &error, {.skipUnwidened = true})) << error;

	for (bool hdr : {false, true})
	{
		auto mesh = BuildBspInsertMesh(map, {.hdr = hdr});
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

TEST(BspInsertMesh, DisplacementIsAGridFromItsStartCorner)
{
	auto mesh = BuildBspInsertMesh(OneDisplacement());
	ASSERT_TRUE(mesh) << mesh.error();
	ASSERT_EQ(mesh->faces, 1u);
	ASSERT_EQ(mesh->batches.size(), 1u);
	const auto& batch = mesh->batches[0];
	EXPECT_EQ(batch.material, "dev/blend");
	ASSERT_EQ(batch.vertices.size(), 25u);
	ASSERT_EQ(batch.indices.size(), 16u * 6u);
	ASSERT_EQ(mesh->pages.size(), 1u);
	float page = static_cast<float>(mesh->pages[0].width);

	auto same = [](const math::Vector3f& a, math::Vector3f b) {
		return std::abs(a.x - b.x) < 1e-3f && std::abs(a.y - b.y) < 1e-3f && std::abs(a.z - b.z) < 1e-3f;
	};
	// vertex i * 5 + j: i runs from the start corner to the next one in winding order, j to the one before it
	EXPECT_TRUE(same(batch.vertices[0].position, {256.0f, 256.0f, 0.0f}));
	EXPECT_TRUE(same(batch.vertices[4].position, {0.0f, 256.0f, 0.0f}));
	EXPECT_TRUE(same(batch.vertices[20].position, {256.0f, 0.0f, 0.0f}));
	EXPECT_TRUE(same(batch.vertices[24].position, {0.0f, 0.0f, 0.0f}));
	EXPECT_TRUE(same(batch.vertices[12].position, {128.0f, 128.0f, 32.0f}));

	// texture coordinates of the flat grid, the lightmap over the whole grid
	EXPECT_FLOAT_EQ(batch.vertices[0].base[0], 64.0f);
	EXPECT_FLOAT_EQ(batch.vertices[0].base[1], -64.0f);
	EXPECT_FLOAT_EQ(batch.vertices[12].base[0], 32.0f);
	EXPECT_FLOAT_EQ(batch.vertices[0].lightmap[0], 0.5f / page);
	EXPECT_FLOAT_EQ(batch.vertices[0].lightmap[1], 0.5f / page);
	EXPECT_FLOAT_EQ(batch.vertices[24].lightmap[0], 8.5f / page);
	EXPECT_FLOAT_EQ(batch.vertices[24].lightmap[1], 8.5f / page);
	EXPECT_FLOAT_EQ(batch.vertices[7].lightmap[0], 4.5f / page);
	EXPECT_FLOAT_EQ(batch.vertices[7].lightmap[1], 2.5f / page);

	for (std::size_t n = 0; n < 25; ++n)
	{
		EXPECT_EQ(batch.vertices[n].color >> 24, n * 10) << n;
		EXPECT_GT(batch.vertices[n].normal.z, 0.7f) << n;
	}
	// the raised middle leans its neighbours' normals away from it
	EXPECT_GT(batch.vertices[11].normal.x, 0.1f);
	EXPECT_TRUE(same(batch.vertices[12].normal, {0.0f, 0.0f, 1.0f}));

	// wound like the face: clockwise seen from above
	for (std::size_t i = 0; i < batch.indices.size(); i += 3)
	{
		math::Vector3d a(batch.vertices[batch.indices[i]].position);
		math::Vector3d b(batch.vertices[batch.indices[i + 1]].position);
		math::Vector3d c(batch.vertices[batch.indices[i + 2]].position);
		EXPECT_LT(math::Cross(b - a, c - a).z, 0.0) << i / 3;
	}
}

TEST(BspInsertMesh, LightmapsPastTheLargestPageGoOnSeveral)
{
	auto path = BigCity();
	if (!path)
		GTEST_SKIP() << "GMX_MAPS_DIR isn't set or has no gm_bigcity.bsp";
	gmxbsp::Map map;
	std::string error;
	ASSERT_TRUE(gmxbsp::Load(path->string().c_str(), map, &error, {.skipUnwidened = true})) << error;

	auto mesh = BuildBspInsertMesh(map, {.maxPageSize = 1024});
	ASSERT_TRUE(mesh) << mesh.error();
	EXPECT_GT(mesh->pages.size(), 1u);
	for (const auto& page : mesh->pages)
	{
		EXPECT_EQ(page.width, 1024);
		EXPECT_EQ(page.height, 1024);
	}
}

TEST(BspInsertMesh, FarMeshIsFewColouredBatches)
{
	auto path = BigCity();
	if (!path)
		GTEST_SKIP() << "GMX_MAPS_DIR isn't set or has no gm_bigcity.bsp";
	gmxbsp::Map map;
	std::string error;
	ASSERT_TRUE(gmxbsp::Load(path->string().c_str(), map, &error, {.skipUnwidened = true})) << error;

	auto mesh = BuildBspInsertMesh(map);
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
