#include "gmx/world/far_cells.h"
#include "gmx/world/flat_ground.h"
#include "gmx/world/world.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <map>
#include <thread>

using namespace gmx::world;

namespace
{
	std::shared_ptr<World> FlatWorld()
	{
		auto world = std::make_shared<World>();
		Layer layer;
		layer.name = "ground";
		layer.generator = std::make_unique<FlatGenerator>(GroundSurface{100.0, "ground"});
		world->layers.push_back(std::move(layer));
		return world;
	}
}

TEST(FarCells, OverlapIsContainment)
{
	FarKey parent{3, {1, -1, 0}};
	EXPECT_TRUE(Overlap(parent, parent));
	EXPECT_TRUE(Overlap(parent, {1, {4, -4, 0}}));
	EXPECT_TRUE(Overlap({1, {7, -1, 3}}, parent));
	EXPECT_FALSE(Overlap(parent, {1, {8, -4, 0}}));
	EXPECT_FALSE(Overlap({2, {2, -2, 0}}, {2, {3, -2, 0}}));
}

TEST(FarCells, ParentStandsInUntilEveryChildIsMade)
{
	FarKey parent{2, {0, 0, 0}};
	std::vector<FarKey> children;
	for (std::int64_t i = 0; i < 4; ++i)
		children.push_back({1, {i & 1, i >> 1, 0}});

	// one child made: the parent still covers all four, alone
	std::vector<FarKey> made{parent, children[0]};
	EXPECT_EQ(FarCellsToDraw(children, made), std::vector<FarKey>{parent});

	// all made: the children, not the parent
	made = {parent, children[0], children[1], children[2], children[3]};
	auto drawn = FarCellsToDraw(children, made);
	std::ranges::sort(drawn);
	auto sorted = children;
	std::ranges::sort(sorted);
	EXPECT_EQ(drawn, sorted);

	// going the other way: the made children stand in for their parent
	made = {children[0], children[1], children[2], children[3]};
	drawn = FarCellsToDraw(std::vector<FarKey>{parent}, made);
	std::ranges::sort(drawn);
	EXPECT_EQ(drawn, sorted);

	// nothing made yet: nothing drawn
	EXPECT_TRUE(FarCellsToDraw(children, {}).empty());
}

TEST(FarCells, EachDetailAddsARingAndCellsDontOverlap)
{
	auto world = FlatWorld();
	gmx::math::Vector3d viewer{1000.0, -3000.0, 200.0};
	double reach = 4194304.0;
	auto wanted = WantedFarCells(*world, viewer, reach);
	ASSERT_FALSE(wanted.empty());

	int coarsest = FarCoarsest(world->chunkSize, reach);
	EXPECT_EQ(wanted.front().detail, coarsest);
	EXPECT_EQ(wanted.back().detail, FarFinest);
	EXPECT_TRUE(std::ranges::is_sorted(wanted, std::greater<>{}, &FarKey::detail));

	std::map<int, int> perDetail;
	for (const auto& key : wanted)
		++perDetail[key.detail];
	for (int detail = FarFinest; detail < coarsest; ++detail)
	{
		EXPECT_GT(perDetail[detail], 0) << detail;
		EXPECT_LT(perDetail[detail], 200) << detail;
	}

	for (std::size_t i = 0; i < wanted.size(); ++i)
		for (std::size_t j = i + 1; j < wanted.size(); ++j)
			ASSERT_FALSE(Overlap(wanted[i], wanted[j])) << i << " " << j;
}

TEST(FarCells, MakerMakesWhatsWanted)
{
	auto world = FlatWorld();
	FarCellMaker maker(world, 2);
	std::vector<FarKey> keys{{1, {0, 0, 0}}, {1, {0, 0, -1}}, {2, {3, 3, -1}}};
	maker.Want(keys);
	std::vector<FarKey> made;
	auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
	while (made.size() < keys.size() && std::chrono::steady_clock::now() < until)
	{
		for (auto& [key, chunk] : maker.Take())
		{
			EXPECT_EQ(chunk.request.detail, key.detail);
			made.push_back(key);
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	std::ranges::sort(made);
	std::ranges::sort(keys);
	EXPECT_EQ(made, keys);
}
