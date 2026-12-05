#include "gmx/world/relight.h"
#include "gmx/world/keyvalue_text.h"
#include "gmx/world/model_lighting.h"

#include "gmxbsplib.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <thread>
#include <cstdlib>
#include <cstring>
#include <filesystem>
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

	/// One 256 square face facing up at z 0, its lightmap a luxel every 32 units: luxel x, y at (32 x, 256 - 32 y)
	gmxbsp::Map OneFace()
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
		face.firstedge = 0;
		face.dispinfo = -1;
		face.styles[0] = 0;
		face.styles[1] = face.styles[2] = face.styles[3] = 255;
		face.lightmapMins[0] = 0;
		face.lightmapMins[1] = -8;
		face.lightmapSize[0] = 8;
		face.lightmapSize[1] = 8;
		map.faces.push_back(face);
		for (int texel = 0; texel < 81; ++texel)
		{
			for (std::uint8_t channel : std::array<std::uint8_t, 4>{128, 128, 128, 0})
				Append(map.stock[8].data, channel);
		}
		gmxbsp::Model world{};
		world.headnode = -1;
		world.numfaces = 1;
		map.models.push_back(world);
		gmxbsp::Leaf leaf{};
		leaf.numleaffaces = 1;
		map.leafs.push_back(leaf);
		map.leafFaces.push_back(0);
		return map;
	}

	math::Vector3f Texel(const std::vector<LightmapPage>& pages, const BspInsertMesh& mesh, int x, int y)
	{
		const auto& lightmap = mesh.lightmaps.at(0);
		const auto& page = pages.at(static_cast<std::size_t>(lightmap.page));
		return page.texels.at(static_cast<std::size_t>(lightmap.y + y) * static_cast<std::size_t>(page.width) + static_cast<std::size_t>(lightmap.x + x));
	}

	std::optional<std::filesystem::path> MapNamed(std::string_view name)
	{
		char* folder = nullptr;
		std::size_t size = 0;
		if (_dupenv_s(&folder, &size, "GMX_MAPS_DIR") != 0 || !folder)
			return std::nullopt;
		std::filesystem::path path = std::filesystem::path(folder) / (std::string(name) + ".bsp");
		std::free(folder);
		if (!std::filesystem::exists(path))
			return std::nullopt;
		return path;
	}

	std::optional<std::filesystem::path> BigCity()
	{
		return MapNamed("gm_bigcity");
	}

	struct Agreement
	{
		double median = 0.0;
		double correlation = 0.0;
	};

	/// Relit luxels against the mesh's own, on the luxels vrad lit
	Agreement AgreementOf(const std::vector<LightmapPage>& vrad, const std::vector<LightmapPage>& relit)
	{
		std::vector<double> ratios;
		double sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
		double n = 0;
		for (std::size_t p = 0; p < relit.size(); ++p)
		{
			for (std::size_t i = 0; i < relit[p].texels.size(); ++i)
			{
				const auto& a = vrad[p].texels[i];
				const auto& b = relit[p].texels[i];
				double x = a.x + a.y + a.z, y = b.x + b.y + b.z;
				if (x < 0.05)
					continue;
				ratios.push_back(y / x);
				sx += x;
				sy += y;
				sxx += x * x;
				syy += y * y;
				sxy += x * y;
				n += 1;
			}
		}
		if (ratios.empty())
			return {};
		std::ranges::sort(ratios);
		return {ratios[ratios.size() / 2], (n * sxy - sx * sy) / std::sqrt((n * sxx - sx * sx) * (n * syy - sy * sy))};
	}
}

TEST(Relight, OpenFaceSeesAllOfTheSunAndSky)
{
	auto map = OneFace();
	auto mesh = BuildBspInsertMesh(map);
	ASSERT_TRUE(mesh) << mesh.error();
	ASSERT_EQ(mesh->lightmaps.size(), 1u);
	BspInsertRelighter relighter(map, *mesh, false);
	EXPECT_EQ(relighter.Luxels(), 81u);
	std::atomic<bool> stop{false};

	SkyLight sun;
	sun.direction = {0.0, 0.0, -1.0};
	sun.sun = {255.0, 127.5, 0.0};
	auto lit = relighter.Light(sun, FineRelight, 2, stop);
	ASSERT_TRUE(lit);
	auto texel = Texel(lit->pages, *mesh, 4, 4);
	EXPECT_NEAR(texel.x, 1.0f, 1e-4);
	EXPECT_NEAR(texel.y, 0.5f, 1e-4);

	SkyLight sky;
	sky.sun = {};
	sky.ambient = {255.0, 255.0, 255.0};
	lit = relighter.Light(sky, FineRelight, 2, stop);
	ASSERT_TRUE(lit);
	EXPECT_NEAR(Texel(lit->pages, *mesh, 0, 0).x, 1.0f, 1e-3);
}

TEST(Relight, KeptSunStaysInThePages)
{
	auto map = OneFace();
	auto mesh = BuildBspInsertMesh(map);
	ASSERT_TRUE(mesh) << mesh.error();
	BspInsertRelighter relighter(map, *mesh, false);
	std::atomic<bool> stop{false};
	SkyLight sun;
	sun.direction = {0.0, 0.0, -1.0};
	sun.sun = {255.0, 127.5, 0.0};
	auto apart = FineRelight;
	apart.sun = false;

	auto lit = relighter.Light(sun, apart, 2, stop);
	ASSERT_TRUE(lit);
	EXPECT_NEAR(Texel(lit->pages, *mesh, 4, 4).x, 0.0f, 1e-4);
	EXPECT_NEAR(Texel(lit->sun, *mesh, 4, 4).x, 1.0f, 1e-4);

	relighter.KeepSun([](std::string_view material) { return material == "dev/blend"; });
	lit = relighter.Light(sun, apart, 2, stop);
	ASSERT_TRUE(lit);
	EXPECT_NEAR(Texel(lit->pages, *mesh, 4, 4).x, 1.0f, 1e-4);
	EXPECT_NEAR(Texel(lit->sun, *mesh, 4, 4).x, 0.0f, 1e-4);
}

TEST(Relight, LuxelsAreWhereTheLightmapVectorsPutThem)
{
	auto map = OneFace();
	// a point light 64 above (0, 0), falling off with the square of distance
	gmxbsp::WorldLight light{};
	light.origin[2] = 64.0;
	light.intensity[0] = light.intensity[1] = light.intensity[2] = 4096.0f;
	light.type = EmitPoint;
	light.quadraticAttn = 1.0f;
	map.worldLights.push_back(light);
	auto mesh = BuildBspInsertMesh(map);
	ASSERT_TRUE(mesh) << mesh.error();
	BspInsertRelighter relighter(map, *mesh, false);
	std::atomic<bool> stop{false};
	auto lit = relighter.Light(SkyLight{.direction = {0, 0, -1}}, CoarseRelight, 1, stop);
	ASSERT_TRUE(lit);
	// luxel (0, 8) is at (0, 0), nearest the light, and (8, 0) at (256, 256). Each is the samples around it, the
	// middles of the squares from x, y to x + 1, y + 1, so the near corner is under the light right below it
	float nearest = Texel(lit->pages, *mesh, 0, 8).x;
	float farthest = Texel(lit->pages, *mesh, 8, 0).x;
	for (int y = 0; y <= 8; ++y)
	{
		for (int x = 0; x <= 8; ++x)
		{
			EXPECT_LE(Texel(lit->pages, *mesh, x, y).x, nearest) << x << " " << y;
			EXPECT_GE(Texel(lit->pages, *mesh, x, y).x, farthest) << x << " " << y;
		}
	}
	for (int i = 0; i < 8; ++i)
	{
		EXPECT_GT(Texel(lit->pages, *mesh, i, 8).x, Texel(lit->pages, *mesh, i + 1, 8).x) << i;
		EXPECT_LT(Texel(lit->pages, *mesh, 0, i).x, Texel(lit->pages, *mesh, 0, i + 1).x) << i;
	}
	// the sample in the square at (0, 7) is at (16, 16)
	double d2 = 16.0 * 16.0 * 2.0 + 64.0 * 64.0;
	EXPECT_LT(nearest, 1.0f);
	EXPECT_GT(nearest, 4096.0 * (64.0 / std::sqrt(d2)) / d2 * 0.8);
}

TEST(Relight, BigCityLikeVrad)
{
	auto path = BigCity();
	if (!path)
		GTEST_SKIP() << "GMX_MAPS_DIR isn't set or has no gm_bigcity.bsp";
	gmxbsp::Map map;
	std::string error;
	ASSERT_TRUE(gmxbsp::Load(path->string().c_str(), map, &error, {.skipUnwidened = true})) << error;
	auto mesh = BuildBspInsertMesh(map, {.hdr = false, .splitClusters = false});
	ASSERT_TRUE(mesh) << mesh.error();
	auto entities = ParseKeyValueBlocks(std::string_view(reinterpret_cast<const char*>(map.stock[0].data.data()), map.stock[0].data.size()));
	auto sky = SkyLightOf(entities, false);
	ASSERT_TRUE(sky);

	// relit with its own sun and sky, against vrad's bake, on the luxels vrad lit
	BspInsertRelighter relighter(map, *mesh, false);
	std::atomic<bool> stop{false};
	auto threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
	auto lit = relighter.Light(*sky, {1, 16, 8}, threads, stop);
	ASSERT_TRUE(lit);
	auto agreement = AgreementOf(mesh->pages, lit->pages);
	EXPECT_GT(agreement.median, 0.8);
	EXPECT_LT(agreement.median, 1.25);
	EXPECT_GT(agreement.correlation, 0.8);

	// models' ambient cubes against vrad's leaf ambient
	auto lighting = ModelLighting::FromMap(map, false, OldAmbientLighting(*path, false));
	auto positions = lighting.SamplePositions();
	ASSERT_FALSE(positions.empty());
	auto probes = relighter.Light(*sky, {1, 16, 8}, threads, stop, positions);
	ASSERT_TRUE(probes);
	auto relit = lighting.WithSamples(probes->probes);
	std::vector<double> cubeRatios;
	for (std::size_t i = 0; i < positions.size(); ++i)
	{
		int leaf = lighting.LeafAt(positions[i]);
		// where models can be
		if (leaf < 0 || (map.leafs[static_cast<std::size_t>(leaf)].contents & 1))
			continue;
		LightCube a, b;
		if (!lighting.AmbientAt(leaf, positions[i], a) || !relit.AmbientAt(leaf, positions[i], b))
			continue;
		double x = 0, y = 0;
		for (int face = 0; face < 6; ++face)
		{
			x += a.faces[face].x + a.faces[face].y + a.faces[face].z;
			y += b.faces[face].x + b.faces[face].y + b.faces[face].z;
		}
		if (x > 0.05)
			cubeRatios.push_back(y / x);
	}
	ASSERT_FALSE(cubeRatios.empty());
	std::ranges::sort(cubeRatios);
	double cubeMedian = cubeRatios[cubeRatios.size() / 2];
	EXPECT_GT(cubeMedian, 0.6) << "quartiles " << cubeRatios[cubeRatios.size() / 4] << " " << cubeRatios[cubeRatios.size() * 3 / 4];
	EXPECT_LT(cubeMedian, 1.6) << "quartiles " << cubeRatios[cubeRatios.size() / 4] << " " << cubeRatios[cubeRatios.size() * 3 / 4];
	std::printf("cubes against vrad: median %.3f, quartiles %.3f %.3f\n", cubeMedian, cubeRatios[cubeRatios.size() / 4],
		cubeRatios[cubeRatios.size() * 3 / 4]);
}

TEST(Relight, ConstructLikeVrad)
{
	// its sun is a switchable light, baked into a second light style, its lamps light rooms below ground, and its 3D
	// skybox has terrain right over the map
	auto path = MapNamed("gm_construct");
	if (!path)
		GTEST_SKIP() << "GMX_MAPS_DIR isn't set or has no gm_construct.bsp";
	gmxbsp::Map map;
	std::string error;
	ASSERT_TRUE(gmxbsp::Load(path->string().c_str(), map, &error, {.skipUnwidened = true})) << error;
	auto mesh = BuildBspInsertMesh(map, {.hdr = false, .splitClusters = false});
	ASSERT_TRUE(mesh) << mesh.error();
	auto entities = ParseKeyValueBlocks(std::string_view(reinterpret_cast<const char*>(map.stock[0].data.data()), map.stock[0].data.size()));
	auto sky = SkyLightOf(entities, false);
	ASSERT_TRUE(sky);

	BspInsertRelighter relighter(map, *mesh, false);
	std::atomic<bool> stop{false};
	auto threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
	auto lit = relighter.Light(*sky, {1, 16, 8}, threads, stop);
	ASSERT_TRUE(lit);
	auto agreement = AgreementOf(mesh->pages, lit->pages);
	EXPECT_GT(agreement.median, 0.85);
	EXPECT_LT(agreement.median, 1.2);
	EXPECT_GT(agreement.correlation, 0.9);
}

TEST(Relight, ProbesSeeTheSkyAboveAndTheFaceBelow)
{
	auto map = OneFace();
	auto mesh = BuildBspInsertMesh(map);
	ASSERT_TRUE(mesh) << mesh.error();
	BspInsertRelighter relighter(map, *mesh, false);
	std::atomic<bool> stop{false};
	SkyLight sky;
	sky.direction = {0, 0, -1};
	sky.sun = {255.0, 255.0, 255.0};
	sky.ambient = {255.0, 255.0, 255.0};
	std::vector<math::Vector3d> probes{{128.0, 128.0, 8.0}};
	auto lit = relighter.Light(sky, CoarseRelight, 1, stop, probes);
	ASSERT_TRUE(lit);
	ASSERT_EQ(lit->probes.size(), 1u);
	const auto& cube = lit->probes[0];
	// the sun isn't in it: the engine adds the sun itself
	EXPECT_NEAR(cube.faces[4].x, 1.0f, 1e-3);
	// below is the world's ground, not sky, and no brush is there to bounce light
	EXPECT_EQ(cube.faces[5].x, 0.0f);
	// sideways: the upper half of the sky, roughly with so few rays
	EXPECT_NEAR(cube.faces[0].x, 0.5f, 0.1f);
}

TEST(Relight, GpuLightsAsTheCpuDoes)
{
	auto path = MapNamed("gm_bigcity");
	if (!path)
		GTEST_SKIP() << "GMX_MAPS_DIR isn't set or has no gm_construct.bsp";
	gmxbsp::Map map;
	std::string error;
	ASSERT_TRUE(gmxbsp::Load(path->string().c_str(), map, &error, {.skipUnwidened = true})) << error;
	auto mesh = BuildBspInsertMesh(map, {.hdr = false, .splitClusters = false});
	ASSERT_TRUE(mesh) << mesh.error();
	auto entities = ParseKeyValueBlocks(std::string_view(reinterpret_cast<const char*>(map.stock[0].data.data()), map.stock[0].data.size()));
	auto sky = SkyLightOf(entities, false);
	ASSERT_TRUE(sky);

	BspInsertRelighter relighter(map, *mesh, false);
	relighter.UseGpu(true);
	if (!relighter.OnGpu())
		GTEST_SKIP() << "no GPU: " << gmx::gpu::RayTracingDevice();
	std::atomic<bool> stop{false};
	auto threads = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
	auto timed = [&](bool gpu) {
		relighter.UseGpu(gpu);
		auto start = std::chrono::steady_clock::now();
		auto lit = relighter.Light(*sky, FineRelight, threads, stop);
		std::printf("%s, %d threads: %.2f s\n", gpu ? gmx::gpu::RayTracingDevice().c_str() : "CPU", threads,
			std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
		return lit;
	};
	// once first, for what's worked out the first time either way lights
	ASSERT_TRUE(relighter.Light(*sky, CoarseRelight, threads, stop));
	auto onGpu = timed(true);
	auto onCpu = timed(false);
	ASSERT_TRUE(onGpu && onCpu);
	// the same rays but all of them, where the CPU skips some
	auto agreement = AgreementOf(onCpu->pages, onGpu->pages);
	EXPECT_GT(agreement.median, 0.97);
	EXPECT_LT(agreement.median, 1.03);
	EXPECT_GT(agreement.correlation, 0.98);
}
