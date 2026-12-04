#include "gmx/world/bsp_insert_mesh.h"
#include "gmx/world/chunk_compiler.h"
#include "gmx/world/chunks.h"
#include "gmx/world/flat_ground.h"
#include "gmx/world/footprints.h"
#include "gmx/world/generator_registry.h"
#include "gmx/world/grid_ground.h"
#include "gmx/world/heightmap_ground.h"
#include "gmx/world/mesh_trace.h"
#include "gmx/world/noise_ground.h"
#include "gmx/world/relight.h"
#include "gmx/world/scatter.h"
#include "gmx/world/triangle_mesh.h"
#include "gmx/world/world.h"

#include "gmxbsplib.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstring>
#include <map>
#include <set>
#include <tuple>

using namespace gmx;
using namespace gmx::world;

namespace
{
	/// A square from (0, 0) to (size, size) at height z, facing up
	TriangleMesh Square(double size, double z)
	{
		TriangleMesh mesh;
		auto material = mesh.Material("gm_construct/flatgrass");
		for (auto [x, y] : {std::pair{0.0, 0.0}, std::pair{size, 0.0}, std::pair{size, size}, std::pair{0.0, size}})
			mesh.vertices.push_back({{x, y, z}, {x, y}});
		mesh.triangles.push_back({{0, 2, 1}, material});
		mesh.triangles.push_back({{0, 3, 2}, material});
		return mesh;
	}

	NoiseGenerator Hills(double height = 0.0)
	{
		NoiseGenerator::Settings settings;
		settings.height = height;
		settings.material = "gm_construct/flatgrass";
		settings.amplitude = 1024.0;
		settings.wavelength = 16384.0;
		settings.seed = 7;
		return NoiseGenerator(settings);
	}

	ChunkRequest RequestFor(const ChunkKey& key)
	{
		ChunkRequest request;
		request.key = key;
		request.bounds = {{key.x * 8192.0, key.y * 8192.0, key.z * 8192.0}, {(key.x + 1) * 8192.0, (key.y + 1) * 8192.0, (key.z + 1) * 8192.0}};
		return request;
	}

	SkyLight Noon()
	{
		SkyLight sky;
		sky.direction = math::Normalized({0.3, 0.2, -1.0});
		sky.sun = {200.0, 200.0, 200.0};
		sky.ambient = {50.0, 60.0, 80.0};
		return sky;
	}
}

TEST(TriangleMesh, LumpRoundTrip)
{
	auto mesh = Square(100.0, 5.0);
	mesh.vertices[1].position.x = 8589934592.25;
	mesh.vertices[3].blend = {10, 20, 30, 40};
	auto lump = MeshLumpOf(mesh);
	auto back = MeshFromLump(lump);
	ASSERT_TRUE(back) << back.error();
	ASSERT_EQ(back->vertices.size(), 4u);
	EXPECT_EQ(back->vertices[1].position.x, 8589934592.25);
	EXPECT_EQ(back->vertices[2].texture[1], 100.0);
	EXPECT_EQ(back->vertices[3].blend, (std::array<std::uint8_t, 4>{10, 20, 30, 40}));
	EXPECT_EQ(back->vertices[0].blend, (std::array<std::uint8_t, 4>{255, 0, 0, 0}));
	ASSERT_EQ(back->triangles.size(), 2u);
	EXPECT_EQ(back->triangles[0].vertices[1], 2u);
	EXPECT_EQ(back->materials, std::vector<std::string>{"gm_construct/flatgrass"});

	lump.resize(lump.size() - 3);
	EXPECT_FALSE(MeshFromLump(lump));
}

TEST(TriangleMesh, SkirtsHangFromOpenEdgesOnly)
{
	auto mesh = Square(10.0, 0.0);
	// the diagonal is shared
	EXPECT_EQ(OpenEdges(mesh).size(), 4u);
	auto skirted = WithSkirts(mesh, 50.0);
	EXPECT_EQ(skirted.triangles.size(), 2u + 4u * 4u);
	EXPECT_EQ(skirted.vertices.size(), 4u + 4u * 2u);
	EXPECT_EQ(BoundsOf(skirted)->min.z, -50.0);
	// on a grid only the edges along its lines: x = 0 and y = 0 on one 1000 apart
	EXPECT_EQ(BorderEdges(mesh, 10.0).size(), 4u);
	EXPECT_EQ(BorderEdges(mesh, 1000.0).size(), 2u);

	auto map = std::make_shared<TriangleMesh>(mesh);
	gmxbsp::Map empty;
	empty.models.emplace_back();
	auto drawn = BuildBspInsertMesh(empty, {.mesh = map.get(), .meshSkirt = 50.0});
	ASSERT_TRUE(drawn) << drawn.error();
	std::size_t indices = 0;
	for (const auto& batch : drawn->batches)
		indices += batch.indices.size();
	EXPECT_EQ(indices, (2u + 4u * 4u) * 3u);
}

TEST(TriangleMesh, FrontIsClockwiseFromAbove)
{
	auto mesh = Square(10.0, 0.0);
	auto normal = TriangleNormal(mesh, mesh.triangles[0]);
	EXPECT_NEAR(normal.z, 1.0, 1e-12);
	for (const auto& n : VertexNormals(mesh))
		EXPECT_NEAR(n.z, 1.0, 1e-12);
}

TEST(NoiseGround, EveryCellOnceAndChunksShareTheirEdges)
{
	auto hills = Hills();
	LayerReads reads;
	// a column of chunks, each cell in the one its lowest corner is in
	std::size_t triangles = 0;
	std::map<std::pair<double, double>, double> heightAt;
	for (std::int64_t x = 0; x < 2; ++x)
	{
		for (std::int64_t z = -2; z < 2; ++z)
		{
			ChunkContent content;
			hills.Generate(RequestFor({x, 0, z}), {}, reads, content);
			if (x == 0)
				triangles += content.mesh.triangles.size();
			for (const auto& vertex : content.mesh.vertices)
			{
				auto [at, added] = heightAt.try_emplace(std::pair{vertex.position.x, vertex.position.y}, vertex.position.z);
				EXPECT_EQ(at->second, vertex.position.z);
			}
		}
	}
	EXPECT_EQ(triangles, 64u * 64u * 2u);
	EXPECT_TRUE(heightAt.contains({8192.0, 0.0}));
	EXPECT_EQ((heightAt[{8192.0, 4096.0}]), hills.HeightAt(8192.0, 4096.0));
}

namespace
{
	/// 3 samples across and 2 up, 4096 apart from (-4096, 0), each stored step 2 units
	std::vector<std::uint8_t> SmallHeightmap()
	{
		std::vector<std::uint8_t> bytes(48);
		auto put = [&](std::size_t at, const auto& value) { std::memcpy(bytes.data() + at, &value, sizeof(value)); };
		put(0, std::uint32_t{0x48584d47});
		put(4, std::uint32_t{1});
		put(8, std::uint32_t{3});
		put(12, std::uint32_t{2});
		put(16, 4096.0);
		put(24, -4096.0);
		put(32, 0.0);
		put(40, 2.0);
		for (std::int16_t h : {std::int16_t{0}, std::int16_t{10}, std::int16_t{20}, std::int16_t{30}, std::int16_t{40}, std::int16_t{50}})
		{
			bytes.resize(bytes.size() + 2);
			std::memcpy(bytes.data() + bytes.size() - 2, &h, 2);
		}
		return bytes;
	}

	/// 2 by 2 over the same ground: all the first texture to the west, all the fourth to the east
	std::vector<std::uint8_t> SmallBlendMap()
	{
		std::vector<std::uint8_t> bytes(40);
		auto put = [&](std::size_t at, const auto& value) { std::memcpy(bytes.data() + at, &value, sizeof(value)); };
		put(0, std::uint32_t{0x57584d47});
		put(4, std::uint32_t{1});
		put(8, std::uint32_t{2});
		put(12, std::uint32_t{2});
		put(16, 8192.0);
		put(24, -4096.0);
		put(32, 0.0);
		for (int row = 0; row < 2; ++row)
			bytes.insert(bytes.end(), {255, 0, 0, 0, 0, 0, 0, 255});
		return bytes;
	}
}

TEST(TriangleMesh, BlendWeightsDrawAsLayers)
{
	auto mesh = Square(100.0, 0.0);
	mesh.vertices[0].blend = {128, 0, 0, 127};
	mesh.vertices[1].blend = {0, 0, 128, 127};
	gmxbsp::Map empty;
	empty.models.emplace_back();
	auto drawn = BuildBspInsertMesh(empty, {.mesh = &mesh});
	ASSERT_TRUE(drawn) << drawn.error();
	std::set<std::uint32_t> speculars;
	for (const auto& batch : drawn->batches)
	{
		for (const auto& vertex : batch.vertices)
			speculars.insert(vertex.specular);
	}
	// the fourth over half, then the third over all that's left
	EXPECT_TRUE(speculars.contains(0x7f000000u));
	EXPECT_TRUE(speculars.contains(0x7f0000ffu)) << ::testing::PrintToString(speculars);
	// the first texture alone
	EXPECT_TRUE(speculars.contains(0u));
}

TEST(HeightmapGround, SamplesBetweenItsPoints)
{
	auto map = ParseHeightmap(SmallHeightmap());
	ASSERT_TRUE(map) << map.error();
	EXPECT_EQ(map->At(-4096.0, 0.0), 0.0);
	EXPECT_EQ(map->At(4096.0, 4096.0), 100.0);
	EXPECT_EQ(map->At(-2048.0, 2048.0), 40.0);
	// past the edge it's the edge
	EXPECT_EQ(map->At(-100000.0, 100000.0), 60.0);

	auto bytes = SmallHeightmap();
	bytes.pop_back();
	EXPECT_FALSE(ParseHeightmap(bytes));
}

TEST(HeightmapGround, GroundFromTheMapsFile)
{
	KeyValues settings;
	settings.pairs = {{"file", "maps/test/heights.gmxh"}, {"material", "gm_construct/flatgrass"}, {"spacing", "512"}};
	GeneratorContext context;
	context.mapFile = [](std::string_view name) -> std::optional<std::vector<std::uint8_t>> {
		if (name == "maps/test/heights.gmxh")
			return SmallHeightmap();
		return std::nullopt;
	};
	auto made = BuiltInGenerators().Make("heightmap", settings, context);
	ASSERT_TRUE(made) << made.error();
	auto map = ParseHeightmap(SmallHeightmap());
	ChunkContent content;
	(*made)->Generate(RequestFor({0, 0, 0}), {}, {}, content);
	ASSERT_FALSE(content.mesh.vertices.empty());
	for (const auto& vertex : content.mesh.vertices)
		EXPECT_DOUBLE_EQ(vertex.position.z, map->At(vertex.position.x, vertex.position.y));

	settings.pairs[0].second = "maps/test/missing.gmxh";
	EXPECT_FALSE(BuiltInGenerators().Make("heightmap", settings, context));
}

TEST(HeightmapGround, BlendWeightsFromItsBlendMap)
{
	auto blend = ParseBlendMap(SmallBlendMap());
	ASSERT_TRUE(blend) << blend.error();
	EXPECT_EQ(blend->At(0.0, 100.0), (std::array<std::uint8_t, 4>{128, 0, 0, 128}));

	KeyValues settings;
	settings.pairs = {{"file", "maps/test/heights.gmxh"}, {"material", "gm_construct/flatgrass"}, {"spacing", "512"},
		{"blendfile", "maps/test/blend.gmxw"}};
	GeneratorContext context;
	context.mapFile = [](std::string_view name) -> std::optional<std::vector<std::uint8_t>> {
		if (name == "maps/test/heights.gmxh")
			return SmallHeightmap();
		if (name == "maps/test/blend.gmxw")
			return SmallBlendMap();
		return std::nullopt;
	};
	auto made = BuiltInGenerators().Make("heightmap", settings, context);
	ASSERT_TRUE(made) << made.error();
	ChunkContent content;
	(*made)->Generate(RequestFor({0, 0, 0}), {}, {}, content);
	ASSERT_FALSE(content.mesh.vertices.empty());
	for (const auto& vertex : content.mesh.vertices)
		EXPECT_EQ(vertex.blend, blend->At(vertex.position.x, vertex.position.y));

	auto bytes = SmallBlendMap();
	bytes.pop_back();
	EXPECT_FALSE(ParseBlendMap(bytes));
}

namespace
{
	/// One feature a call: style, flags, size, points
	struct FeatureBytes
	{
		std::vector<std::uint8_t> bytes{'G', 'M', 'X', 'F', 1, 0, 0, 0, 0, 0, 0, 0};

		void Add(std::uint8_t style, std::uint8_t flags, float size, std::initializer_list<std::pair<double, double>> points)
		{
			auto put = [&](const auto& value) {
				auto at = bytes.size();
				bytes.resize(at + sizeof(value));
				std::memcpy(bytes.data() + at, &value, sizeof(value));
			};
			put(style);
			put(flags);
			put(size);
			put(static_cast<std::uint32_t>(points.size()));
			for (auto [x, y] : points)
			{
				put(x);
				put(y);
			}
			++bytes[8];
		}
	};

	/// Made with the map file at "maps/test/features.gmxf", on flat ground at 100
	std::unique_ptr<Generator> MadeOn(std::string_view name, std::vector<std::pair<std::string, std::string>> pairs, std::vector<std::uint8_t> file,
		const FlatGenerator& ground)
	{
		KeyValues settings;
		settings.pairs = std::move(pairs);
		settings.pairs.push_back({"file", "maps/test/features.gmxf"});
		GeneratorContext context;
		context.reads = {&ground};
		context.mapFile = [file](std::string_view wanted) -> std::optional<std::vector<std::uint8_t>> {
			if (wanted == "maps/test/features.gmxf")
				return file;
			return std::nullopt;
		};
		auto made = BuiltInGenerators().Make(name, settings, context);
		EXPECT_TRUE(made) << (made ? "" : made.error());
		return made ? std::move(*made) : nullptr;
	}

	FlatGenerator GroundAt100()
	{
		GroundSurface surface;
		surface.height = 100.0;
		surface.material = "gm_construct/flatgrass";
		return FlatGenerator(surface);
	}
}

TEST(GridGround, SurfaceIsTheMeshAtEachDetail)
{
	NoiseGenerator::Settings settings;
	settings.material = "gm_construct/flatgrass";
	settings.height = 1000.0;
	settings.amplitude = 800.0;
	settings.wavelength = 4096.0;
	NoiseGenerator noise(settings);
	for (int detail : {0, 2})
	{
		ChunkContent content;
		noise.Generate(RequestFor({0, 0, 0}), {}, {}, content);
		if (detail > 0)
		{
			content = {};
			auto request = RequestFor({0, 0, 0});
			request.detail = detail;
			noise.Generate(request, {}, {}, content);
		}
		ASSERT_FALSE(content.mesh.triangles.empty());
		for (const auto& triangle : content.mesh.triangles)
		{
			math::Vector3d middle{};
			for (auto corner : triangle.vertices)
				middle += content.mesh.vertices[corner].position / 3.0;
			EXPECT_NEAR(*noise.SurfaceAt(middle.x, middle.y, detail), middle.z, 1e-6);
		}
	}
}

TEST(GridGround, LowGroundIsCutAlongItsHeight)
{
	ChunkContent content;
	GridGround(RequestFor({0, 0, 0}), {}, 256.0, "gm_construct/flatgrass", TextureAxis{}, TextureAxis{{0.0, -1.0, 0.0}},
		[](double x, double y) { return 10.0 + x * 0.01 + y * 0.003; }, content, "nature/sandfloor010a", 40.0);
	auto low = content.mesh.Material("nature/sandfloor010a");
	std::set<std::uint32_t> used;
	int onTheLine = 0;
	for (const auto& vertex : content.mesh.vertices)
		onTheLine += vertex.position.z == 40.0;
	for (const auto& triangle : content.mesh.triangles)
	{
		used.insert(triangle.material);
		for (auto corner : triangle.vertices)
		{
			double z = content.mesh.vertices[corner].position.z;
			if (triangle.material == low)
				EXPECT_LE(z, 40.0);
			else
				EXPECT_GE(z, 40.0);
		}
	}
	EXPECT_EQ(used.size(), 2u);
	EXPECT_GT(onTheLine, 0);
}

TEST(Features, OutlinesTriangulateInsideOut)
{
	// an L, counter-clockwise
	std::vector<math::Vector3d> outline{{0, 0, 0}, {2, 0, 0}, {2, 1, 0}, {1, 1, 0}, {1, 2, 0}, {0, 2, 0}};
	auto triangles = Triangulate(outline);
	ASSERT_EQ(triangles.size(), 4u);
	double area = 0.0;
	for (const auto& t : triangles)
	{
		const auto &a = outline[t[0]], &b = outline[t[1]], &c = outline[t[2]];
		double cross = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
		// clockwise seen from above
		EXPECT_LT(cross, 0.0);
		area -= cross * 0.5;
	}
	EXPECT_DOUBLE_EQ(area, 3.0);

	FeatureBytes file;
	file.Add(1, 0, 64.0f, {{0.0, 0.0}, {10.0, 0.0}});
	auto features = ParseFeatures(file.bytes);
	ASSERT_TRUE(features) << features.error();
	ASSERT_EQ(features->size(), 1u);
	EXPECT_EQ((*features)[0].style, 1);
	EXPECT_EQ((*features)[0].max.x, 10.0);
	file.bytes.pop_back();
	EXPECT_FALSE(ParseFeatures(file.bytes));
}

TEST(Features, PathsLieOnTheGroundAndBridgesCross)
{
	auto ground = GroundAt100();
	FeatureBytes file;
	// a road across two chunks, and a bridge from (0, 4096) to (12288, 4096)
	file.Add(0, 0, 256.0f, {{1000.0, 1000.0}, {12000.0, 1000.0}});
	file.Add(1, Feature::Bridge, 512.0f, {{0.0, 4096.0}, {12288.0, 4096.0}});
	auto paths = MadeOn("paths", {{"materials", "concrete/concretefloor001a;concrete/concretefloor002a"}, {"lift", "4"}, {"deck", "0"}},
		file.bytes, ground);
	ASSERT_TRUE(paths);
	std::size_t triangles = 0;
	for (std::int64_t x = 0; x < 2; ++x)
	{
		ChunkContent content;
		paths->Generate(RequestFor({x, 0, 0}), {}, {}, content);
		for (const auto& vertex : content.mesh.vertices)
			EXPECT_DOUBLE_EQ(vertex.position.z, 104.0);
		for (const auto& triangle : content.mesh.triangles)
		{
			// each in the chunk its middle is in
			double middle = 0.0;
			for (auto corner : triangle.vertices)
				middle += content.mesh.vertices[corner].position.x / 3.0;
			EXPECT_GE(middle, x * 8192.0);
			EXPECT_LT(middle, (x + 1) * 8192.0);
		}
		triangles += content.mesh.triangles.size();
	}
	EXPECT_GT(triangles, 0u);
}

TEST(Features, BridgeDecksFaceOutward)
{
	auto ground = GroundAt100();
	FeatureBytes file;
	file.Add(0, Feature::Bridge, 512.0f, {{0.0, 4096.0}, {4096.0, 4096.0}});
	auto paths = MadeOn("paths", {{"materials", "concrete/concretefloor001a"}, {"lift", "4"}, {"deck", "48"}}, file.bytes, ground);
	ASSERT_TRUE(paths);
	ChunkContent content;
	paths->Generate(RequestFor({0, 0, 0}), {}, {}, content);
	int up = 0, down = 0, sides = 0;
	for (const auto& triangle : content.mesh.triangles)
	{
		auto a = content.mesh.vertices[triangle.vertices[0]].position, b = content.mesh.vertices[triangle.vertices[1]].position,
			 c = content.mesh.vertices[triangle.vertices[2]].position;
		// clockwise seen from the front
		auto normal = math::Cross(c - a, b - a);
		double y = (a.y + b.y + c.y) / 3.0 - 4096.0;
		if (normal.z > 0.0)
		{
			++up;
			EXPECT_DOUBLE_EQ(a.z, 104.0);
		}
		else if (normal.z < 0.0)
		{
			++down;
			EXPECT_DOUBLE_EQ(a.z, 56.0);
		}
		else
		{
			++sides;
			EXPECT_GT(normal.y * y, 0.0);
		}
	}
	EXPECT_GT(up, 0);
	EXPECT_EQ(up, down);
	EXPECT_EQ(2 * up, sides);
}

TEST(Features, BridgesRiseOnPiers)
{
	auto ground = GroundAt100();
	FeatureBytes file;
	file.Add(0, Feature::Bridge, 512.0f, {{0.0, 4096.0}, {4096.0, 4096.0}});
	auto paths = MadeOn("paths",
		{{"materials", "concrete/concretefloor001a"}, {"lift", "4"}, {"rise", "1000"}, {"piers", "1000"}, {"pierwidth", "16"}}, file.bytes,
		ground);
	ASSERT_TRUE(paths);
	ChunkContent content;
	paths->Generate(RequestFor({0, 0, 0}), {}, {}, content);
	double high = 0.0;
	int pierFeet = 0;
	for (const auto& vertex : content.mesh.vertices)
	{
		high = std::max(high, vertex.position.z);
		pierFeet += vertex.position.z == 96.0;
	}
	// no steeper than 6%
	EXPECT_NEAR(high, 104.0 + 0.06 * 4096.0 / 3.14159265358979, 1e-6);
	// four spread along it, but only the middle two clear the ground by their width
	EXPECT_EQ(pierFeet, 2 * 4 * 2);
}

TEST(Features, FootprintsPickTheirWallsAndLineUpStoreys)
{
	auto ground = GroundAt100();
	FeatureBytes file;
	for (int i = 0; i < 16; ++i)
	{
		double x = 100.0 + i * 400.0;
		file.Add(0, 0, 256.0f, {{x, 100.0}, {x + 300.0, 100.0}, {x + 300.0, 400.0}, {x, 400.0}});
	}
	auto buildings = MadeOn("footprints", {{"walls", "plaster/plasterwall003a, brick/brickwall003a"}, {"roof", "concrete/concretefloor008a"}},
		file.bytes, ground);
	ASSERT_TRUE(buildings);
	ChunkContent content;
	buildings->Generate(RequestFor({0, 0, 0}), {}, {}, content);
	auto roof = content.mesh.Material("concrete/concretefloor008a");
	std::set<std::uint32_t> walls;
	for (const auto& triangle : content.mesh.triangles)
	{
		if (triangle.material == roof)
			continue;
		walls.insert(triangle.material);
		for (auto corner : triangle.vertices)
		{
			const auto& vertex = content.mesh.vertices[corner];
			// a quarter unit a texel from the ground up
			EXPECT_DOUBLE_EQ(vertex.texture[1], -(vertex.position.z - 100.0) / 0.25);
		}
	}
	EXPECT_EQ(walls.size(), 2u);

	// further out, the far ones
	auto far = MadeOn("footprints",
		{{"walls", "plaster/plasterwall003a"}, {"roof", "concrete/concretefloor008a"}, {"farwalls", "dev/dev_measurewall01a"},
			{"farroof", "dev/dev_measuregeneric01"}, {"fararea", "1"}},
		file.bytes, ground);
	ASSERT_TRUE(far);
	auto request = RequestFor({0, 0, 0});
	request.detail = 1;
	ChunkContent distant;
	far->Generate(request, {}, {}, distant);
	ASSERT_FALSE(distant.mesh.triangles.empty());
	EXPECT_EQ(distant.mesh.materials, (std::vector<std::string>{"dev/dev_measurewall01a", "dev/dev_measuregeneric01"}));
}

TEST(Features, FootprintsStandOnTheGround)
{
	auto ground = GroundAt100();
	FeatureBytes file;
	file.Add(0, 0, 300.0f, {{100.0, 100.0}, {600.0, 100.0}, {600.0, 400.0}, {100.0, 400.0}});
	auto buildings = MadeOn("footprints", {{"walls", "plaster/plasterwall003a"}, {"roof", "concrete/concretefloor008a"}, {"sink", "16"}},
		file.bytes, ground);
	ASSERT_TRUE(buildings);
	ChunkContent content;
	buildings->Generate(RequestFor({0, 0, 0}), {}, {}, content);
	// four walls of two triangles and a roof of two
	ASSERT_EQ(content.mesh.triangles.size(), 10u);
	double low = 1e9, high = -1e9;
	for (const auto& vertex : content.mesh.vertices)
	{
		low = std::min(low, vertex.position.z);
		high = std::max(high, vertex.position.z);
	}
	EXPECT_EQ(low, 84.0);
	EXPECT_EQ(high, 400.0);
	// in the chunk below, nothing
	ChunkContent below;
	buildings->Generate(RequestFor({0, 0, -1}), {}, {}, below);
	EXPECT_TRUE(below.mesh.triangles.empty());
}

TEST(NoiseGround, CoarserDetailHasFewerTriangles)
{
	auto hills = Hills();
	LayerReads reads;
	std::size_t full = 0;
	std::size_t coarse = 0;
	for (std::int64_t z = -2; z < 2; ++z)
	{
		ChunkContent content;
		auto request = RequestFor({0, 0, z});
		hills.Generate(request, {}, reads, content);
		full += content.mesh.triangles.size();
		ChunkContent less;
		request.detail = 2;
		hills.Generate(request, {}, reads, less);
		coarse += less.mesh.triangles.size();
	}
	EXPECT_EQ(coarse * 16, full);
}

TEST(NoiseGround, ClearStampsLeaveCellsOut)
{
	auto hills = Hills();
	LayerReads reads;
	Stamp clear{Stamp::Kind::Clear, {{0.0, 0.0, -100000.0}, {1024.0, 1024.0, 100000.0}}, 0.0, 1};
	std::size_t triangles = 0;
	for (std::int64_t z = -2; z < 2; ++z)
	{
		ChunkContent content;
		hills.Generate(RequestFor({0, 0, z}), std::span(&clear, 1), reads, content);
		triangles += content.mesh.triangles.size();
	}
	EXPECT_EQ(triangles, (64u * 64u - 8u * 8u) * 2u);
}

TEST(MeshTrace, BoxLandsOnTheSquare)
{
	MeshTraceTree tree(std::make_shared<const TriangleMesh>(Square(1000.0, 0.0)));
	math::Vector3d extents{16.0, 16.0, 36.0};
	auto hit = tree.Sweep({500.0, 500.0, 100.0}, {0.0, 0.0, -200.0}, extents);
	ASSERT_TRUE(hit);
	EXPECT_FALSE(hit->startSolid);
	EXPECT_NEAR(hit->normal.z, 1.0, 1e-12);
	EXPECT_NEAR(hit->distance, 0.0, 1e-12);
	// stops DIST_EPSILON above it
	EXPECT_NEAR(100.0 - 200.0 * hit->fraction - 36.0, TraceEpsilon, 1e-9);

	// from below, a ray
	auto under = tree.Sweep({200.0, 300.0, -50.0}, {0.0, 0.0, 100.0}, {});
	ASSERT_TRUE(under);
	EXPECT_NEAR(under->normal.z, -1.0, 1e-12);

	EXPECT_FALSE(tree.Sweep({1500.0, 500.0, 100.0}, {0.0, 0.0, -200.0}, extents));
	EXPECT_FALSE(tree.Sweep({500.0, 500.0, 100.0}, {0.0, 0.0, -50.0}, extents));

	// standing in it
	auto inside = tree.Sweep({500.0, 500.0, 10.0}, {}, extents);
	ASSERT_TRUE(inside);
	EXPECT_TRUE(inside->startSolid);
	// leaving it upwards is free
	EXPECT_FALSE(tree.Sweep({500.0, 500.0, 10.0}, {0.0, 0.0, 50.0}, extents));
}

TEST(MeshTrace, RaysOnEdgesAndCornersHit)
{
	MeshTraceTree tree(std::make_shared<const TriangleMesh>(Square(1000.0, 0.0)));
	// on the diagonal the two triangles share, on a corner, on an outside edge
	for (auto [x, y] : {std::pair{500.0, 500.0}, std::pair{0.0, 0.0}, std::pair{1000.0, 300.0}})
	{
		auto hit = tree.Sweep({x, y, 100.0}, {0.0, 0.0, -200.0}, {});
		ASSERT_TRUE(hit) << x << " " << y;
		EXPECT_NEAR(hit->normal.z, 1.0, 1e-12);
	}
}

TEST(MeshTrace, SlidesAlongASlope)
{
	auto mesh = Square(1000.0, 0.0);
	// raise one edge: a slope up along x
	mesh.vertices[1].position.z = 500.0;
	mesh.vertices[2].position.z = 500.0;
	MeshTraceTree tree(std::make_shared<const TriangleMesh>(mesh));
	auto hit = tree.Sweep({800.0, 500.0, 600.0}, {0.0, 0.0, -600.0}, {16.0, 16.0, 16.0});
	ASSERT_TRUE(hit);
	EXPECT_LT(hit->normal.x, 0.0);
	EXPECT_GT(hit->normal.z, 0.8);
}

TEST(ChunkCompiler, AMeshChunkKeepsItsMeshBeside)
{
	// all in one chunk's height
	auto hills = Hills(4096.0);
	LayerReads reads;
	ChunkKey key{3, -2, 0};
	ChunkContent content;
	for (key.z = -2; key.z < 2 && content.mesh.Empty(); ++key.z)
		hills.Generate(RequestFor(key), {}, reads, content);
	--key.z;
	ASSERT_FALSE(content.mesh.Empty());
	auto origin = RequestFor(key).bounds.min;
	auto sky = Noon();
	auto compiled = CompileChunk(content, origin, &sky);
	ASSERT_TRUE(compiled) << compiled.error();
	// in the chunk's coordinates
	auto bounds = BoundsOf(compiled->mesh);
	ASSERT_TRUE(bounds);
	EXPECT_EQ(bounds->min.x, 0.0);
	EXPECT_EQ(bounds->max.x, 8192.0);
	EXPECT_NEAR(compiled->bounds.min.z, bounds->min.z, 0.01);

	gmxbsp::Map map;
	std::string error;
	ASSERT_TRUE(gmxbsp::LoadMemory(compiled->bsp.data(), compiled->bsp.size(), map, &error)) << error;
	EXPECT_TRUE(map.faces.empty());
	// the mesh's material and the placeholder brush's nodraw
	ASSERT_EQ(map.texinfo.size(), 2u);
	EXPECT_NEAR(map.models[0].maxs[2], bounds->max.z, 0.01);

	auto mesh = BuildBspInsertMesh(map, {.mesh = &compiled->mesh});
	ASSERT_TRUE(mesh) << mesh.error();
	ASSERT_FALSE(mesh->charts.empty());
	std::size_t charted = 0;
	for (const auto& chart : mesh->charts)
		charted += chart.triangles.size();
	EXPECT_EQ(charted, compiled->mesh.triangles.size());
	std::size_t indices = 0;
	for (const auto& batch : mesh->batches)
		indices += batch.indices.size();
	EXPECT_EQ(indices, compiled->mesh.triangles.size() * 3);

	BspInsertRelighter relighter(map, *mesh, false, &compiled->mesh);
	EXPECT_GT(relighter.Luxels(), 0u);
	std::atomic<bool> stop{false};
	auto lit = relighter.Light(sky, CoarseRelight, 2, stop);
	ASSERT_TRUE(lit);
	// the middle of the biggest chart is lit
	const auto* biggest = &mesh->charts.front();
	for (const auto& chart : mesh->charts)
	{
		if (chart.triangles.size() > biggest->triangles.size())
			biggest = &chart;
	}
	const auto& page = lit->pages[static_cast<std::size_t>(biggest->page)];
	const auto& texel = page.texels[static_cast<std::size_t>(biggest->y + biggest->height / 2) * static_cast<std::size_t>(page.width) +
		static_cast<std::size_t>(biggest->x + biggest->width / 2)];
	EXPECT_GT(texel.x, 0.05f);
}

TEST(NoiseGround, SurroundingsAreTheNeighboursInTheChunksCoordinates)
{
	gmxbsp::Map map;
	std::string lump = "{\n\"classname\" \"gmx_world\"\n}\n{\n\"classname\" \"gmx_layer\"\n\"generator\" \"noise\"\n"
					   "\"material\" \"gm_construct/flatgrass\"\n\"height\" \"4096\"\n\"amplitude\" \"512\"\n}\n";
	map.gmxLumps[gmxbsp::WorldLump].data.assign(lump.begin(), lump.end());
	map.gmxLumps[gmxbsp::WorldLump].data.push_back(0);
	map.stock[0].data = {'\0'};
	auto world = WorldOf("gmx_test", map, nullptr);
	ASSERT_TRUE(world) << world.error();
	ChunkKey key{5, -3, 0};
	auto origin = ChunkBounds(key, (*world)->chunkSize).min;
	auto around = SurroundingsOf(**world, key, origin);
	// the eight columns around it, each 64 by 64 cells
	EXPECT_EQ(around.triangles.size(), 8u * 64u * 64u * 2u);
	auto bounds = BoundsOf(around);
	ASSERT_TRUE(bounds);
	EXPECT_EQ(bounds->min.x, -8192.0);
	EXPECT_EQ(bounds->max.y, 16384.0);
}

TEST(TriangleMesh, NeighboursSmoothTheEdgeNormals)
{
	// two squares meeting at x = 10, the second tipped up
	auto left = Square(10.0, 0.0);
	TriangleMesh right;
	auto material = right.Material("gm_construct/flatgrass");
	for (auto [x, y, z] : {std::tuple{10.0, 0.0, 0.0}, std::tuple{20.0, 0.0, 10.0}, std::tuple{20.0, 10.0, 10.0}, std::tuple{10.0, 10.0, 0.0}})
		right.vertices.push_back({{x, y, z}, {0.0f, 0.0f}});
	right.triangles.push_back({{0, 2, 1}, material});
	right.triangles.push_back({{0, 3, 2}, material});
	auto alone = VertexNormals(left);
	auto among = VertexNormals(left, &right);
	// vertex 1 is (10, 0, 0), on the shared edge
	EXPECT_NEAR(alone[1].x, 0.0, 1e-12);
	EXPECT_LT(among[1].x, -0.1);
	EXPECT_NEAR(among[0].x, 0.0, 1e-12);
}

TEST(MeshTrace, TheTreeFindsWhatEveryTriangleWould)
{
	auto hills = Hills(4096.0);
	ChunkContent content;
	hills.Generate(RequestFor({0, 0, 0}), {}, LayerReads{}, content);
	auto mesh = std::make_shared<const TriangleMesh>(content.mesh);
	MeshTraceTree tree(mesh);
	std::uint64_t seed = 12345;
	auto next = [&] {
		seed = seed * 6364136223846793005ull + 1442695040888963407ull;
		return static_cast<double>(seed >> 11) / 9007199254740992.0;
	};
	int hits = 0;
	for (int i = 0; i < 300; ++i)
	{
		math::Vector3d start{next() * 8192.0, next() * 8192.0, 4096.0 + 3000.0 * next()};
		math::Vector3d delta{(next() - 0.5) * 16000.0, (next() - 0.5) * 16000.0, -6000.0 * next()};
		// straight down too, as traces for the ground are
		if (i % 3 == 0)
			delta = {0.0, 0.0, -8000.0};
		math::Vector3d extents = i % 2 ? math::Vector3d{16.0, 16.0, 36.0} : math::Vector3d{};
		auto fast = tree.Sweep(start, delta, extents);
		// every triangle, each as a tree of its own
		std::optional<MeshHit> slow;
		for (const auto& triangle : mesh->triangles)
		{
			auto one = std::make_shared<TriangleMesh>();
			one->materials = mesh->materials;
			for (auto corner : triangle.vertices)
				one->vertices.push_back(mesh->vertices[corner]);
			one->triangles.push_back({{0, 1, 2}, triangle.material});
			auto hit = MeshTraceTree(one).Sweep(start, delta, extents);
			if (hit && (!slow || hit->fraction < slow->fraction))
				slow = hit;
		}
		ASSERT_EQ(fast.has_value(), slow.has_value()) << i;
		if (fast)
		{
			EXPECT_NEAR(fast->fraction, slow->fraction, 1e-9) << i;
			++hits;
		}
	}
	EXPECT_GT(hits, 50);
}

TEST(Scatter, KeepsToItsMaterialsAndClearOfWhatItAvoids)
{
	// grass west of x = 6000, sand east of it, and a road along x = 4000 to 4200
	auto strip = [](double from, double to, std::string_view material) {
		TriangleMesh mesh;
		auto drawn = mesh.Material(material);
		for (auto [x, y] : {std::pair{from, 0.0}, std::pair{to, 0.0}, std::pair{to, 8192.0}, std::pair{from, 8192.0}})
			mesh.vertices.push_back({{x, y, 0.0}, {x, y}});
		mesh.triangles.push_back({{0, 2, 1}, drawn});
		mesh.triangles.push_back({{0, 3, 2}, drawn});
		return mesh;
	};
	ChunkContent ground, road;
	ground.mesh = strip(0.0, 6000.0, "gm_construct/flatgrass");
	Append(ground.mesh, strip(6000.0, 8192.0, "nature/sandfloor010a"));
	road.mesh = strip(4000.0, 4200.0, "concrete/concretefloor001a");
	ScatterGenerator::Settings settings;
	settings.models = {{"models/a.mdl", 1.0}};
	settings.density = 40.0;
	settings.materials = {"GM_CONSTRUCT/FLATGRASS"};
	settings.avoid = {"road"};
	settings.clearance = 50.0;
	ScatterGenerator scatter(settings, {"ground", "road"}, {});
	LayerReads reads;
	reads.Add("ground", &ground);
	reads.Add("road", &road);
	ChunkContent content;
	scatter.Generate(RequestFor({0, 0, 0}), {}, reads, content);
	EXPECT_GT(content.props.size(), 500u);
	for (const auto& prop : content.props)
	{
		EXPECT_LT(prop.origin.x, 6000.0);
		EXPECT_FALSE(prop.origin.x > 3950.0 && prop.origin.x < 4250.0) << prop.origin.x;
	}
}

TEST(Scatter, FollowsABlendTexturesShare)
{
	// the second texture all over at x = 0, none at x = 8192
	TriangleMesh mesh;
	auto material = mesh.Material("gmx/ground");
	for (auto [x, y] : {std::pair{0.0, 0.0}, std::pair{8192.0, 0.0}, std::pair{8192.0, 8192.0}, std::pair{0.0, 8192.0}})
	{
		MeshVertex vertex{{x, y, 0.0}, {x, y}};
		vertex.blend = x == 0.0 ? std::array<std::uint8_t, 4>{0, 255, 0, 0} : std::array<std::uint8_t, 4>{255, 0, 0, 0};
		mesh.vertices.push_back(vertex);
	}
	mesh.triangles.push_back({{0, 2, 1}, material});
	mesh.triangles.push_back({{0, 3, 2}, material});
	ChunkContent ground;
	ground.mesh = mesh;
	ScatterGenerator::Settings settings;
	settings.models = {{"models/a.mdl", 1.0}};
	settings.density = 40.0;
	settings.blendTexture = 2;
	settings.blendShare = 0.75;
	ScatterGenerator scatter(settings, {"ground"}, {});
	LayerReads reads;
	reads.Add("ground", &ground);
	ChunkContent content;
	scatter.Generate(RequestFor({0, 0, 0}), {}, reads, content);
	EXPECT_GT(content.props.size(), 100u);
	for (const auto& prop : content.props)
		EXPECT_LE(prop.origin.x, 2048.0 + 1e-6);
}

TEST(Scatter, PropsOnTheGroundItReads)
{
	auto worldWith = [](std::string_view scatter) {
		gmxbsp::Map map;
		std::string lump = "{\n\"classname\" \"gmx_world\"\n}\n{\n\"classname\" \"gmx_layer\"\n\"name\" \"hills\"\n\"generator\" \"noise\"\n"
						   "\"material\" \"gm_construct/flatgrass\"\n\"height\" \"4096\"\n\"amplitude\" \"512\"\n}\n"
						   "{\n\"classname\" \"gmx_layer\"\n\"generator\" \"scatter\"\n\"reads\" \"hills\"\n" +
			std::string(scatter) + "}\n";
		map.gmxLumps[gmxbsp::WorldLump].data.assign(lump.begin(), lump.end());
		map.gmxLumps[gmxbsp::WorldLump].data.push_back(0);
		map.stock[0].data = {'\0'};
		return WorldOf("gmx_test", map, nullptr);
	};
	auto world = worldWith("\"models\" \"models/a.mdl;models/b.mdl:3\"\n\"density\" \"20\"\n\"scale\" \"0.5 2\"\n\"skin\" \"1\"\n\"fademaxdist\" \"3000\"\n\"seed\" \"5\"\n");
	ASSERT_TRUE(world) << world.error();
	ChunkKey key{2, -1, 0};
	auto chunk = GenerateChunk(**world, key);
	ASSERT_EQ(chunk.layers.size(), 2u);
	const auto& props = chunk.layers[1].props;
	// about 20 a million square units over 8192 squared: 1342
	EXPECT_GT(props.size(), 1100u);
	EXPECT_LT(props.size(), 1600u);
	std::size_t b = 0;
	for (const auto& prop : props)
	{
		EXPECT_GE(prop.origin.x, 2 * 8192.0);
		EXPECT_LE(prop.origin.x, 3 * 8192.0);
		EXPECT_GE(prop.scale, 0.5f);
		EXPECT_LE(prop.scale, 2.0f);
		EXPECT_EQ(prop.skin, 1);
		EXPECT_EQ(prop.fadeMin, -1.0f);
		EXPECT_EQ(prop.fadeMax, 3000.0f);
		b += prop.model == "models/b.mdl" ? 1 : 0;
	}
	EXPECT_GT(b * 10, props.size() * 6);
	// the same again
	auto again = GenerateChunk(**world, key);
	ASSERT_EQ(again.layers[1].props.size(), props.size());
	EXPECT_EQ(again.layers[1].props[10].origin, props[10].origin);
	// nothing coarser, and nothing high above the ground
	EXPECT_TRUE(GenerateChunk(**world, ChunkKey{1, -1, 0}, 1).layers[1].props.empty());
	EXPECT_EQ(OccupancyOf(**world, ChunkBounds({2, -1, 3}, 8192.0)), Occupancy::Empty);

	auto steep = worldWith("\"models\" \"models/a.mdl\"\n\"density\" \"20\"\n\"maxslope\" \"2\"\n");
	ASSERT_TRUE(steep) << steep.error();
	EXPECT_LT(GenerateChunk(**steep, key).layers[1].props.size(), props.size());

	// as shadows around the chunk: a triangle each, standing where it stands
	TriangleMesh shape;
	auto material = shape.Material("prop");
	shape.vertices = {{{0.0, 0.0, 0.0}, {0.0, 0.0}}, {{10.0, 0.0, 0.0}, {0.0, 0.0}}, {{0.0, 0.0, 10.0}, {0.0, 0.0}}};
	shape.triangles.push_back({{0, 1, 2}, material});
	auto shapes = [&](std::string_view model) { return model == "models/b.mdl" ? &shape : nullptr; };
	TriangleMesh shadows;
	auto around = SurroundingsOf(**world, key, ChunkBounds(key, 8192.0).min, 0, shapes, &shadows);
	EXPECT_TRUE(around.triangles.empty());
	EXPECT_EQ(shadows.triangles.size(), b);
	auto without = SurroundingsOf(**world, key, ChunkBounds(key, 8192.0).min, 0);
	EXPECT_TRUE(without.triangles.empty());
}

TEST(Scatter, FarDetailsKeepSomeOfTheNearPlaces)
{
	// flat, so every detail's ground is the same
	TriangleMesh mesh;
	auto material = mesh.Material("gm_construct/flatgrass");
	for (auto [x, y] : {std::pair{0.0, 0.0}, std::pair{32768.0, 0.0}, std::pair{32768.0, 32768.0}, std::pair{0.0, 32768.0}})
		mesh.vertices.push_back({{x, y, 100.0}, {x, y}});
	mesh.triangles.push_back({{0, 2, 1}, material});
	mesh.triangles.push_back({{0, 3, 2}, material});
	ChunkContent ground;
	ground.mesh = mesh;
	ScatterGenerator::Settings settings;
	settings.models = {{"models/a.mdl", 1.0}, {"models/b.mdl", 1.0}};
	settings.density = 2.0;
	settings.minScale = 0.5;
	settings.maxScale = 2.0;
	settings.fadeMin = 1000.0f;
	settings.fadeMax = 2000.0f;
	settings.farDetail = 2;
	ScatterGenerator scatter(settings, {"ground"}, {});
	LayerReads reads;
	reads.Add("ground", &ground);
	auto placed = [&](int detail) {
		ChunkRequest request;
		request.detail = detail;
		request.bounds = {{0.0, 0.0, 0.0}, {32768.0, 32768.0, 32768.0}};
		ChunkContent content;
		scatter.Generate(request, {}, reads, content);
		return content.props;
	};
	auto same = [](const Prop& a, const Prop& b) {
		return a.model == b.model && a.origin.x == b.origin.x && a.origin.y == b.origin.y && a.angles.y == b.angles.y && a.scale == b.scale;
	};
	std::vector<std::vector<Prop>> byDetail{placed(0), placed(1), placed(2)};
	EXPECT_TRUE(placed(3).empty());
	for (int detail = 1; detail <= 2; ++detail)
	{
		const auto& finer = byDetail[static_cast<std::size_t>(detail - 1)];
		const auto& coarser = byDetail[static_cast<std::size_t>(detail)];
		// a quarter at odd details, the same at even ones
		double kept = detail % 2 == 1 ? 0.25 : 1.0;
		EXPECT_NEAR(static_cast<double>(coarser.size()), finer.size() * kept, finer.size() / 16.0) << detail;
		for (const auto& prop : coarser)
		{
			EXPECT_TRUE(std::ranges::any_of(finer, [&](const Prop& near) { return same(prop, near); })) << detail;
			EXPECT_EQ(prop.fadeMax, 0.0f);
		}
	}
	EXPECT_EQ(byDetail[0].front().fadeMax, 2000.0f);
}
