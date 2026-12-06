#include "gmx/world/boxes.h"
#include "gmx/world/flat_ground.h"
#include "gmx/world/generator_registry.h"

#include <gtest/gtest.h>

#include <string>

using namespace gmx;
using namespace gmx::world;

namespace
{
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
		auto made = BuiltInGenerators().Make(name, settings, {});
		EXPECT_TRUE(made) << (made ? "" : made.error());
		return made ? std::move(*made) : nullptr;
	}
}

TEST(GeneratorRegistry, UnknownNamesListTheKnownOnes)
{
	auto made = BuiltInGenerators().Make("mountains", {}, {});
	ASSERT_FALSE(made);
	EXPECT_NE(made.error().find("mountains"), std::string::npos);
	EXPECT_NE(made.error().find("scatter"), std::string::npos);
}

TEST(GeneratorRegistry, NamesAreTakenOnce)
{
	GeneratorRegistry registry;
	AddBuiltInGenerators(registry);
	EXPECT_FALSE(registry.Add("flat", &MakeFlatGenerator));
	EXPECT_EQ(registry.Names().size(), 7u);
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
