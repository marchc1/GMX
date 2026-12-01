#include "gmx/world/boxes.h"
#include "gmx/world/chunks.h"
#include "gmx/world/flat_ground.h"
#include "gmx/world/generator_registry.h"
#include "gmx/world/bsp_insert_catalog.h"
#include "gmx/world/bsp_insert_generators.h"
#include "gmx/world/world.h"

#include "gmxbsplib.h"

#include <gtest/gtest.h>

#include <cmath>
#include <cstring>
#include <map>
#include <string>

using namespace gmx;
using namespace gmx::world;

namespace
{
	/// gm_bigcity's world model, near enough
	constexpr partition::Bounds City{{-13313.0, -13313.0, -11793.0}, {13313.0, 13313.0, 6145.0}};

	class FakeCatalog final : public BspInsertCatalog
	{
	public:
		std::map<std::string, partition::Bounds, std::less<>> maps{{"gm_bigcity", City}};

		std::expected<partition::Bounds, std::string> BoundsOf(std::string_view map) const override
		{
			auto found = maps.find(map);
			if (found == maps.end())
				return std::unexpected("not here");
			return found->second;
		}
	};

	gmxbsp::Bytes Text(std::string_view text)
	{
		gmxbsp::Bytes bytes(text.begin(), text.end());
		bytes.push_back(0);
		return bytes;
	}

	KeyValues Settings(std::initializer_list<std::pair<std::string, std::string>> pairs)
	{
		KeyValues values;
		values.pairs.assign(pairs.begin(), pairs.end());
		return values;
	}

	double Volume(const partition::Bounds& box)
	{
		return (box.max.x - box.min.x) * (box.max.y - box.min.y) * (box.max.z - box.min.z);
	}

	/// A brush made by BoxBrush, back as a box
	partition::Bounds BoxOf(const Brush& brush)
	{
		partition::Bounds box;
		for (const auto& side : brush.sides)
		{
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				if (side.normal[axis] == 1.0)
					box.max[axis] = side.distance;
				else if (side.normal[axis] == -1.0)
					box.min[axis] = -side.distance;
			}
		}
		return box;
	}

	double BrushVolume(const ChunkContent& content)
	{
		double total = 0.0;
		for (const auto& brush : content.brushes)
			total += Volume(BoxOf(brush));
		return total;
	}

	ChunkRequest Request(const partition::Bounds& bounds)
	{
		ChunkRequest request;
		request.bounds = bounds;
		return request;
	}

	std::unique_ptr<Generator> Make(std::string_view name, const KeyValues& settings)
	{
		FakeCatalog catalog;
		auto made = BuiltInGenerators().Make(name, settings, GeneratorContext{&catalog});
		EXPECT_TRUE(made) << (made ? "" : made.error());
		return made ? std::move(*made) : nullptr;
	}

	std::expected<std::shared_ptr<World>, std::string> WorldFrom(std::string_view lump)
	{
		gmxbsp::Map map;
		map.gmxLumps[WorldLump].data = Text(lump);
		FakeCatalog catalog;
		return WorldOf("gmx_test", map, &catalog);
	}
}

TEST(GeneratorRegistry, UnknownNamesListTheKnownOnes)
{
	auto made = BuiltInGenerators().Make("mountains", {}, {});
	ASSERT_FALSE(made);
	EXPECT_NE(made.error().find("mountains"), std::string::npos);
	EXPECT_NE(made.error().find("island_grid"), std::string::npos);
}

TEST(GeneratorRegistry, NamesAreTakenOnce)
{
	GeneratorRegistry registry;
	AddBuiltInGenerators(registry);
	EXPECT_FALSE(registry.Add("flat", &MakeFlatGenerator));
	EXPECT_EQ(registry.Names().size(), 3u);
}

TEST(Boxes, SubtractKeepsTheRestAndNothingOverlaps)
{
	partition::Bounds box{{0.0, 0.0, 0.0}, {10.0, 10.0, 10.0}};
	partition::Bounds hole{{2.0, 3.0, -5.0}, {4.0, 20.0, 6.0}};
	auto pieces = Subtract(box, hole);
	double total = 0.0;
	for (std::size_t i = 0; i < pieces.size(); ++i)
	{
		total += Volume(pieces[i]);
		EXPECT_FALSE(OverlapsInside(pieces[i], hole));
		for (std::size_t j = i + 1; j < pieces.size(); ++j)
			EXPECT_FALSE(OverlapsInside(pieces[i], pieces[j]));
	}
	EXPECT_DOUBLE_EQ(total, 1000.0 - 2.0 * 7.0 * 6.0);
	EXPECT_EQ(Subtract(box, {{20.0, 20.0, 20.0}, {30.0, 30.0, 30.0}}).size(), 1u);
	EXPECT_TRUE(Subtract(box, {{-1.0, -1.0, -1.0}, {11.0, 11.0, 11.0}}).empty());
}

TEST(FlatGenerator, OccupancyFromTheHeight)
{
	auto flat = Make("flat", Settings({{"height", "0"}}));
	ASSERT_TRUE(flat);
	EXPECT_EQ(flat->OccupancyIn({{0.0, 0.0, -100.0}, {10.0, 10.0, -1.0}}), Occupancy::Full);
	EXPECT_EQ(flat->OccupancyIn({{0.0, 0.0, 1.0}, {10.0, 10.0, 100.0}}), Occupancy::Empty);
	EXPECT_EQ(flat->OccupancyIn({{0.0, 0.0, -1.0}, {10.0, 10.0, 1.0}}), Occupancy::Maybe);
}

TEST(FlatGenerator, AChunkAcrossTheGroundIsOneSlab)
{
	auto flat = Make("flat", Settings({{"height", "100"}, {"material", "gm_construct/flatgrass"}}));
	ASSERT_TRUE(flat);
	ChunkContent content;
	flat->Generate(Request({{0.0, 0.0, 0.0}, {8192.0, 8192.0, 8192.0}}), {}, {}, content);
	ASSERT_EQ(content.brushes.size(), 1u);
	auto box = BoxOf(content.brushes[0]);
	EXPECT_EQ(box.max.z, 100.0);
	EXPECT_EQ(box.min.z, 0.0);
	EXPECT_EQ(content.brushes[0].sides[0].material, "gm_construct/flatgrass");
	EXPECT_EQ(content.brushes[0].sides[1].material, "tools/toolsnodraw");
}

TEST(FlatGenerator, BuriedChunksHaveNoVisibleTop)
{
	auto flat = Make("flat", Settings({{"height", "100"}, {"material", "gm_construct/flatgrass"}}));
	ASSERT_TRUE(flat);
	ChunkContent content;
	flat->Generate(Request({{0.0, 0.0, -8192.0}, {8192.0, 8192.0, 0.0}}), {}, {}, content);
	ASSERT_EQ(content.brushes.size(), 1u);
	EXPECT_EQ(content.brushes[0].sides[0].material, "tools/toolsnodraw");
}

TEST(FlatGenerator, ClearStampsCutHoles)
{
	auto flat = Make("flat", Settings({{"height", "0"}}));
	ASSERT_TRUE(flat);
	partition::Bounds chunk{{0.0, 0.0, -100.0}, {1000.0, 1000.0, 100.0}};
	Stamp hole{Stamp::Kind::Clear, {{200.0, 200.0, -1000.0}, {400.0, 600.0, 1000.0}}};
	ChunkContent content;
	flat->Generate(Request(chunk), std::span(&hole, 1), {}, content);
	EXPECT_DOUBLE_EQ(BrushVolume(content), 1000.0 * 1000.0 * 100.0 - 200.0 * 400.0 * 100.0);
	for (const auto& brush : content.brushes)
		EXPECT_FALSE(OverlapsInside(BoxOf(brush), hole.region));
}

TEST(FlatGenerator, FlattenStampsSetTheirOwnHeight)
{
	auto flat = Make("flat", Settings({{"height", "0"}, {"material", "grass"}}));
	ASSERT_TRUE(flat);
	partition::Bounds chunk{{0.0, 0.0, -100.0}, {1000.0, 1000.0, 100.0}};
	Stamp pad{Stamp::Kind::Flatten, {{0.0, 0.0, -1000.0}, {500.0, 1000.0, 1000.0}}, 50.0};
	ChunkContent content;
	flat->Generate(Request(chunk), std::span(&pad, 1), {}, content);
	EXPECT_DOUBLE_EQ(BrushVolume(content), 500.0 * 1000.0 * 100.0 + 500.0 * 1000.0 * 150.0);
	int tops = 0;
	for (const auto& brush : content.brushes)
	{
		if (brush.sides[0].material == "grass")
		{
			++tops;
			auto box = BoxOf(brush);
			EXPECT_EQ(box.max.z, box.max.x <= 500.0 ? 50.0 : 0.0);
		}
	}
	EXPECT_EQ(tops, 2);
}

TEST(BspInserts, QuarterTurnsTurnTheBounds)
{
	partition::Bounds local{{0.0, 0.0, 0.0}, {10.0, 2.0, 1.0}};
	auto once = PlacedBounds(local, {100.0, 0.0, 0.0}, 1);
	EXPECT_EQ(once.min, (math::Vector3d{98.0, 0.0, 0.0}));
	EXPECT_EQ(once.max, (math::Vector3d{100.0, 10.0, 1.0}));
	auto twice = PlacedBounds(local, {}, 2);
	EXPECT_EQ(twice.min, (math::Vector3d{-10.0, -2.0, 0.0}));
	EXPECT_EQ(PlacedBounds(local, {}, 4).max, local.max);
}

TEST(BspInserts, OneBspInsertClaimsItsBounds)
{
	auto bspInsert = Make("island", Settings({{"map", "gm_bigcity"}, {"origin", "100000 0 0"}}));
	ASSERT_TRUE(bspInsert);
	auto request = Request({{98304.0, 0.0, 0.0}, {106496.0, 8192.0, 8192.0}});
	std::vector<Stamp> stamps;
	bspInsert->StampsIn(request, stamps);
	ASSERT_EQ(stamps.size(), 1u);
	EXPECT_EQ(stamps[0].region.min.x, 100000.0 - 13313.0);
	ChunkContent content;
	bspInsert->Generate(request, {}, {}, content);
	ASSERT_EQ(content.bspInserts.size(), 1u);
	EXPECT_EQ(content.bspInserts[0].map, "gm_bigcity");
	EXPECT_EQ(bspInsert->OccupancyIn({{0.0, 0.0, 0.0}, {8192.0, 8192.0, 8192.0}}), Occupancy::Empty);
}

TEST(BspInserts, UnknownMapsAreRefused)
{
	FakeCatalog catalog;
	auto made = BuiltInGenerators().Make("island", Settings({{"map", "gm_nowhere"}}), GeneratorContext{&catalog});
	ASSERT_FALSE(made);
	EXPECT_NE(made.error().find("gm_nowhere"), std::string::npos);
	EXPECT_FALSE(BuiltInGenerators().Make("island", Settings({{"map", "gm_bigcity"}}), {}));
}

TEST(BspInsertGrid, AFiveByFiveGrid)
{
	auto grid = Make("island_grid",
		Settings({{"map", "gm_bigcity"}, {"start", "0 0 0"}, {"origin", "500 500 0"}, {"spacing", "26626 26626 0"}, {"count", "5 5 1"}}));
	ASSERT_TRUE(grid);
	// the chunk at the origin overlaps the first city only
	ChunkContent first;
	grid->Generate(Request({{0.0, 0.0, 0.0}, {8192.0, 8192.0, 8192.0}}), {}, {}, first);
	ASSERT_EQ(first.bspInserts.size(), 1u);
	EXPECT_EQ(first.bspInserts[0].id, "0,0,0");
	// one across the seam between the first two
	ChunkContent seam;
	grid->Generate(Request({{12288.0, 0.0, 0.0}, {20480.0, 8192.0, 8192.0}}), {}, {}, seam);
	ASSERT_EQ(seam.bspInserts.size(), 2u);
	EXPECT_EQ(seam.bspInserts[1].id, "1,0,0");
	EXPECT_EQ(seam.bspInserts[1].origin.x, 26626.0);
	// past the last city
	double end = 4.0 * 26626.0 + 13313.0;
	EXPECT_EQ(grid->OccupancyIn({{end, 0.0, 0.0}, {end + 8192.0, 8192.0, 8192.0}}), Occupancy::Empty);
	EXPECT_EQ(grid->OccupancyIn({{end - 1.0, 0.0, 0.0}, {end + 8192.0, 8192.0, 8192.0}}), Occupancy::Maybe);
	EXPECT_EQ(grid->OccupancyIn({{-20000.0, 0.0, 0.0}, {-13313.0, 8192.0, 8192.0}}), Occupancy::Empty);
}

TEST(BspInsertGrid, EndlessGoesOnFarOut)
{
	auto grid = Make("island_grid", Settings({{"map", "gm_bigcity"}, {"spacing", "26626 26626 0"}, {"count", "0 0 1"}}));
	ASSERT_TRUE(grid);
	double far = 8589934592.0;
	ChunkContent content;
	grid->Generate(Request({{far, -far, 0.0}, {far + 8192.0, -far + 8192.0, 8192.0}}), {}, {}, content);
	ASSERT_FALSE(content.bspInserts.empty());
	for (const auto& bspInsert : content.bspInserts)
	{
		EXPECT_TRUE(OverlapsInside(bspInsert.bounds, {{far, -far, 0.0}, {far + 8192.0, -far + 8192.0, 8192.0}}));
		EXPECT_EQ(std::fmod(bspInsert.origin.x, 26626.0), 0.0);
	}
}

TEST(BspInsertGrid, BspInsertsMayNotOverlap)
{
	FakeCatalog catalog;
	auto made = BuiltInGenerators().Make("island_grid", Settings({{"map", "gm_bigcity"}, {"spacing", "20000 26626 0"}, {"count", "2 2 1"}}),
		GeneratorContext{&catalog});
	ASSERT_FALSE(made);
	EXPECT_NE(made.error().find("spacing"), std::string::npos);
	// one along an axis needs no spacing there
	EXPECT_TRUE(BuiltInGenerators().Make("island_grid", Settings({{"map", "gm_bigcity"}, {"spacing", "26626 0 0"}, {"count", "3 1 1"}}),
		GeneratorContext{&catalog}));
}

TEST(WorldLayers, ACityGridOnFlatGround)
{
	auto world = WorldFrom(
		"{\n\"classname\" \"gmx_world\"\n\"seed\" \"18446744073709551615\"\n\"chunksize\" \"4096\"\n}\n"
		"{\n\"classname\" \"gmx_layer\"\n\"name\" \"cities\"\n\"generator\" \"island_grid\"\n\"map\" \"gm_bigcity\"\n"
		"\"spacing\" \"30000 30000 0\"\n\"count\" \"5 5 1\"\n}\n"
		"{\n\"classname\" \"gmx_layer\"\n\"name\" \"ground\"\n\"generator\" \"flat\"\n\"height\" \"-11000\"\n"
		"\"reads\" \"cities\"\n}\n");
	ASSERT_TRUE(world) << world.error();
	EXPECT_EQ((*world)->seed, 18446744073709551615ull);
	EXPECT_EQ((*world)->chunkSize, 4096.0);
	ASSERT_EQ((*world)->layers.size(), 2u);
	EXPECT_EQ((*world)->layers[1].reads, (std::vector<std::size_t>{0}));
	ASSERT_TRUE((*world)->ground);

	partition::Bounds second{City.min + math::Vector3d{30000.0, 0.0, 0.0}, City.max + math::Vector3d{30000.0, 0.0, 0.0}};
	auto noGroundInCities = [&](const GeneratedChunk& chunk) {
		for (const auto& brush : chunk.layers[1].brushes)
		{
			EXPECT_FALSE(OverlapsInside(BoxOf(brush), City));
			EXPECT_FALSE(OverlapsInside(BoxOf(brush), second));
		}
	};

	// inside the first city: one BSP-insert, and ground only under it
	auto inside = GenerateChunk(**world, ChunkAt({0.0, 0.0, -12000.0}, 4096.0));
	ASSERT_EQ(inside.layers[0].bspInserts.size(), 1u);
	EXPECT_EQ(inside.layers[0].bspInserts[0].id, "cities/0,0,0");
	noGroundInCities(inside);
	for (const auto& brush : inside.layers[1].brushes)
		EXPECT_LE(BoxOf(brush).max.z, City.min.z);

	// between two cities the ground comes up to its height
	auto between = GenerateChunk(**world, ChunkAt({14000.0, 0.0, -12000.0}, 4096.0));
	noGroundInCities(between);
	bool top = false;
	for (const auto& brush : between.layers[1].brushes)
		top = top || BoxOf(brush).max.z == -11000.0;
	EXPECT_TRUE(top);
	EXPECT_EQ(OccupancyOf(**world, {{14000.0, 0.0, 100.0}, {14100.0, 100.0, 200.0}}), Occupancy::Empty);

	// what answers ground queries outside chunks sees the same holes
	EXPECT_TRUE(GroundCleared(**world, {0.0, 0.0, -11000.0}));
	EXPECT_FALSE(GroundCleared(**world, {14000.0, 0.0, -11000.0}));
	EXPECT_FALSE(GroundCleared(**world, {0.0, 0.0, -14000.0}));
	auto holes = GroundHoles(**world, {{10000.0, -100.0, -12000.0}, {20000.0, 100.0, -11000.0}});
	EXPECT_EQ(holes.size(), 2u);
}

TEST(WorldLayers, BspInsertEntitiesAreLayers)
{
	auto world = WorldFrom("{\n\"classname\" \"gmx_world\"\n}\n"
						   "{\n\"classname\" \"gmx_island\"\n\"map\" \"gm_bigcity\"\n\"origin\" \"50000 0 0\"\n\"name\" \"east\"\n}\n");
	ASSERT_TRUE(world) << world.error();
	ASSERT_EQ((*world)->layers.size(), 1u);
	EXPECT_FALSE((*world)->ground);
	auto chunk = GenerateChunk(**world, ChunkAt({50000.0, 0.0, 0.0}, 8192.0));
	ASSERT_EQ(chunk.layers[0].bspInserts.size(), 1u);
	EXPECT_EQ(chunk.layers[0].bspInserts[0].id, "east");
}

TEST(WorldLayers, ReadsNameEarlierLayers)
{
	auto later = WorldFrom("{\n\"classname\" \"gmx_world\"\n}\n"
						   "{\n\"classname\" \"gmx_layer\"\n\"generator\" \"flat\"\n\"height\" \"0\"\n\"reads\" \"ocean\"\n}\n"
						   "{\n\"classname\" \"gmx_layer\"\n\"name\" \"ocean\"\n\"generator\" \"flat\"\n\"height\" \"0\"\n}\n");
	ASSERT_FALSE(later);
	EXPECT_NE(later.error().find("ocean"), std::string::npos);
	auto twice = WorldFrom("{\n\"classname\" \"gmx_world\"\n}\n"
						   "{\n\"classname\" \"gmx_layer\"\n\"name\" \"a\"\n\"generator\" \"flat\"\n\"height\" \"0\"\n}\n"
						   "{\n\"classname\" \"gmx_layer\"\n\"name\" \"a\"\n\"generator\" \"flat\"\n\"height\" \"0\"\n}\n");
	ASSERT_FALSE(twice);
	EXPECT_NE(twice.error().find("taken"), std::string::npos);
}

TEST(WorldLayers, BadWorldSettingsAreRefused)
{
	EXPECT_FALSE(WorldFrom("{\n\"classname\" \"gmx_world\"\n\"seed\" \"-1\"\n}\n"));
	EXPECT_FALSE(WorldFrom("{\n\"classname\" \"gmx_world\"\n\"chunksize\" \"0\"\n}\n"));
	EXPECT_FALSE(WorldFrom("{\n\"classname\" \"gmx_layer\"\n\"generator\" \"flat\"\n\"height\" \"0\"\n}\n"));
}

TEST(Chunks, KeysFloorTowardsMinusInfinity)
{
	EXPECT_EQ(ChunkAt({-1.0, 0.0, 8192.0}, 8192.0), (ChunkKey{-1, 0, 1}));
	auto bounds = ChunkBounds({-1, 0, 1}, 8192.0);
	EXPECT_EQ(bounds.min, (math::Vector3d{-8192.0, 0.0, 8192.0}));
	EXPECT_EQ(bounds.max, (math::Vector3d{0.0, 8192.0, 16384.0}));
}

TEST(BspInsertCatalog, ReadsTheWorldModelFromAStockHeader)
{
	std::vector<std::uint8_t> header(1036);
	std::uint32_t ident = 0x50534256;
	std::int32_t version = 20;
	std::memcpy(header.data(), &ident, 4);
	std::memcpy(header.data() + 4, &version, 4);
	std::int32_t lump[4] = {2000, 48, 0, 0};
	std::memcpy(header.data() + 8 + 14 * 16, lump, sizeof(lump));
	std::vector<std::uint8_t> model(48);
	float bounds[6] = {-13313.0f, -13313.0f, -11793.0f, 13313.0f, 13313.0f, 6145.0f};
	std::memcpy(model.data(), bounds, sizeof(bounds));
	auto read = StockMapBounds(header, model);
	ASSERT_TRUE(read) << read.error();
	EXPECT_EQ(read->min.z, -11793.0);
	EXPECT_EQ(read->max.x, 13313.0);

	version = 0x00584d47;
	std::memcpy(header.data() + 4, &version, 4);
	EXPECT_FALSE(StockMapBounds(header, model));
}

TEST(BspInsertCatalog, NamesArentPaths)
{
	MapFolderCatalog catalog({"."});
	for (auto name : {"../gm_bigcity", "maps/gm_bigcity", "c:gm_bigcity", "..", ""})
	{
		auto found = catalog.BoundsOf(name);
		ASSERT_FALSE(found) << name;
		EXPECT_NE(found.error().find("isn't a map name"), std::string::npos) << name;
	}
}
