#include "gmx/partition/spatial_grid.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <random>
#include <set>
#include <vector>

using gmx::math::Vector3d;
namespace partition = gmx::partition;

namespace
{
	constexpr partition::ListMask ClientLists = 0x1AC;
	constexpr partition::ListMask Solid = 0x1;
	constexpr partition::ListMask Trigger = 0x2;
	constexpr partition::ListMask ClientSolid = 0x4;

	// 2^33, the target distance
	constexpr double Far = 8589934592.0;

	int entities[64];

	partition::Bounds Cube(Vector3d center, double half)
	{
		return {center - Vector3d{half, half, half}, center + Vector3d{half, half, half}};
	}

	class Grid : public testing::Test
	{
	protected:
		partition::Handle Add(const partition::Bounds& bounds, partition::ListMask lists = Solid, int entity = 0)
		{
			auto handle = grid_.Create(&entities[entity]);
			grid_.AddLists(handle, lists);
			grid_.Place(handle, bounds);
			return handle;
		}

		std::set<void*> Box(const partition::Bounds& box, partition::ListMask lists = Solid)
		{
			std::vector<partition::Match> out;
			grid_.QueryBox(lists, box, out);
			return Entities(out);
		}

		std::set<void*> Point(Vector3d point, partition::ListMask lists = Solid)
		{
			std::vector<partition::Match> out;
			grid_.QueryPoint(lists, point, out);
			return Entities(out);
		}

		std::set<void*> Sweep(const partition::Sweep& sweep, partition::ListMask lists = Solid)
		{
			std::vector<partition::Match> out;
			grid_.QuerySweep(lists, sweep, out);
			return Entities(out);
		}

		static std::set<void*> Entities(const std::vector<partition::Match>& matches)
		{
			std::set<void*> set;
			for (const auto& match : matches)
				EXPECT_TRUE(set.insert(match.entity).second) << "returned twice";
			return set;
		}

		partition::SpatialGrid grid_{ClientLists};
	};
}

TEST_F(Grid, BoxEdgesCountAndElementsArePadded)
{
	Add({{0, 0, 0}, {10, 10, 10}});

	EXPECT_EQ(Box({{10, 0, 0}, {20, 10, 10}}).size(), 1u);
	EXPECT_EQ(Box({{10 + partition::Padding, 0, 0}, {20, 10, 10}}).size(), 1u);
	EXPECT_TRUE(Box({{10.04, 0, 0}, {20, 10, 10}}).empty());
}

TEST_F(Grid, PointsOnTheEdgeAreInside)
{
	Add({{0, 0, 0}, {10, 10, 10}});

	EXPECT_EQ(Point({10 + partition::Padding, 5, 5}).size(), 1u);
	EXPECT_TRUE(Point({10.04, 5, 5}).empty());
}

TEST_F(Grid, SweepsHitWhatTheyPassThrough)
{
	Add(Cube({100, 0, 0}, 8));

	EXPECT_EQ(Sweep({{0, 0, 0}, {200, 0, 0}, {}}).size(), 1u);
	EXPECT_TRUE(Sweep({{0, 0, 0}, {50, 0, 0}, {}}).empty()) << "stops short";
	EXPECT_TRUE(Sweep({{0, 20, 0}, {200, 0, 0}, {}}).empty()) << "passes beside";
	EXPECT_EQ(Sweep({{0, 20, 0}, {200, 0, 0}, {0, 13, 0}}).size(), 1u) << "a hull wide enough to clip it";
	EXPECT_EQ(Sweep({{100, 100, 0}, {0, -200, 0}, {}}).size(), 1u) << "only one axis moves";
}

TEST_F(Grid, ListsAndTreesFilter)
{
	Add(Cube({0, 0, 0}, 8), Solid, 0);
	Add(Cube({0, 0, 0}, 8), Trigger, 1);
	Add(Cube({0, 0, 0}, 8), ClientSolid, 2);

	EXPECT_EQ(Box(Cube({0, 0, 0}, 1), Solid), std::set<void*>{&entities[0]});
	EXPECT_EQ(Box(Cube({0, 0, 0}, 1), Solid | Trigger), (std::set<void*>{&entities[0], &entities[1]}));
	EXPECT_EQ(Box(Cube({0, 0, 0}, 1), ClientSolid), std::set<void*>{&entities[2]});
	// a client list sends the query to the client tree, which has no server elements in it
	EXPECT_EQ(Box(Cube({0, 0, 0}, 1), ClientSolid | Solid), std::set<void*>{&entities[2]});
}

TEST_F(Grid, ListsCanChangeWithoutMoving)
{
	auto handle = Add(Cube({0, 0, 0}, 8), Solid);
	grid_.RemoveLists(handle, Solid);
	EXPECT_TRUE(Box(Cube({0, 0, 0}, 1)).empty());

	grid_.AddLists(handle, Solid | Trigger);
	EXPECT_EQ(Box(Cube({0, 0, 0}, 1), Trigger).size(), 1u);

	grid_.SetLists(handle, 0);
	EXPECT_TRUE(Box(Cube({0, 0, 0}, 1), Solid | Trigger).empty());
}

TEST_F(Grid, MovingLeavesTheOldPlace)
{
	auto handle = Add(Cube({0, 0, 0}, 8));
	grid_.Move(handle, Cube({5000, 0, 0}, 8));

	EXPECT_TRUE(Box(Cube({0, 0, 0}, 1)).empty());
	EXPECT_EQ(Box(Cube({5000, 0, 0}, 1)).size(), 1u);
}

TEST_F(Grid, PlaceOnlyAddsTreesItIsntInYet)
{
	auto handle = Add(Cube({0, 0, 0}, 8));
	grid_.Place(handle, Cube({5000, 0, 0}, 8));

	EXPECT_EQ(Box(Cube({0, 0, 0}, 1)).size(), 1u);
}

TEST_F(Grid, HiddenAndDestroyedElementsDisappear)
{
	auto hidden = Add(Cube({0, 0, 0}, 8), Solid, 0);
	auto destroyed = Add(Cube({0, 0, 0}, 8), Solid, 1);

	std::vector<partition::Match> before;
	grid_.QueryBox(Solid, Cube({0, 0, 0}, 1), before);
	ASSERT_EQ(before.size(), 2u);

	grid_.SetHidden(hidden, true);
	grid_.Destroy(destroyed);
	EXPECT_TRUE(Box(Cube({0, 0, 0}, 1)).empty());
	for (const auto& match : before)
		EXPECT_FALSE(grid_.StillValid(match));

	// a reused handle is a different element
	auto reused = Add(Cube({0, 0, 0}, 8), Solid, 2);
	EXPECT_EQ(reused, destroyed);
	for (const auto& match : before)
		EXPECT_FALSE(grid_.StillValid(match));

	grid_.SetHidden(hidden, false);
	EXPECT_EQ(Box(Cube({0, 0, 0}, 1)).size(), 2u);
}

TEST_F(Grid, NoWorldBounds)
{
	Add(Cube({Far, 0, 0}, 20), Solid, 0);
	Add(Cube({-Far, Far, -Far}, 20), Solid, 1);
	Add(Cube({0x1p50, 0, 0}, 20), Solid, 2);

	EXPECT_EQ(Box(Cube({Far, 0, 0}, 1)), std::set<void*>{&entities[0]});
	EXPECT_EQ(Point({-Far, Far, -Far + 19}), std::set<void*>{&entities[1]});
	EXPECT_EQ(Sweep({{Far - 1000, 0, 0}, {2000, 0, 0}, {}}), std::set<void*>{&entities[0]});
	EXPECT_EQ(Sweep({{0x1p50, 0, 1000}, {0, 0, -2000}, {}}), std::set<void*>{&entities[2]});
}

TEST_F(Grid, HugeElementsAreFoundAnywhereInside)
{
	Add({{-1e7, -1e7, -100}, {1e7, 1e7, 0}}, Solid, 0);

	EXPECT_EQ(Point({9e6, -9e6, -50}).size(), 1u);
	EXPECT_EQ(Sweep({{3e6, 3e6, 100}, {0, 0, -200}, {}}).size(), 1u);
	EXPECT_TRUE(Point({0, 0, 50}).empty());
}

TEST_F(Grid, GarbageBoundsDontBreakIt)
{
	constexpr double nan = std::numeric_limits<double>::quiet_NaN();
	constexpr double inf = std::numeric_limits<double>::infinity();
	Add({{nan, 0, 0}, {nan, 1, 1}}, Solid, 0);
	Add({{-inf, -inf, -inf}, {inf, inf, inf}}, Solid, 1);
	Add(Cube({1e300, 0, 0}, 1), Solid, 2);
	Add(Cube({0, 0, 0}, 1), Solid, 3);

	EXPECT_EQ(Box(Cube({0, 0, 0}, 2)), (std::set<void*>{&entities[1], &entities[3]}));
	EXPECT_EQ(Box({{-inf, -inf, -inf}, {inf, inf, inf}}).size(), 3u);
	EXPECT_EQ(Sweep({{-1e301, 0, 0}, {2e301, 0, 0}, {}}).size(), 3u);
}

TEST_F(Grid, LongTracesStayCheap)
{
	std::vector<int> crowd(2000);
	for (int i = 0; i < 2000; ++i)
	{
		auto handle = grid_.Create(&crowd[i]);
		grid_.AddLists(handle, Solid);
		grid_.Place(handle, Cube({i * 300.0, 1000.0, 0}, 10));
	}
	Add(Cube({Far / 2, 0, 0}, 10), Solid, 1);

	auto start = std::chrono::steady_clock::now();
	std::set<void*> hit;
	for (int i = 0; i < 100; ++i)
		hit = Sweep({{-Far, 0, 0}, {2 * Far, 0, 0}, {}});
	for (int i = 0; i < 1000; ++i)
		Sweep({{0, 1000, 0}, {56755, 0, 0}, {}});
	auto elapsed = std::chrono::steady_clock::now() - start;

	EXPECT_EQ(hit, std::set<void*>{&entities[1]});
	EXPECT_LT(std::chrono::duration<double>(elapsed).count(), 2.0);
}

// Lua can give a hull with mins past maxs
TEST_F(Grid, InsideOutSweepsStayCheap)
{
	Add(Cube({0, 0, 0}, 10), Solid, 0);
	Add(Cube({0, 4e9, 5e4}, 10), Solid, 1);

	auto start = std::chrono::steady_clock::now();
	Sweep({{0, 0, 0}, {0, 8e9, 1e5}, {152, 0, -1}});
	Sweep({{0, 0, 0}, {0, 8e9, 1e5}, {-152, -1, -1}});
	EXPECT_TRUE(Box({{0, 0, 1}, {0, std::numeric_limits<double>::max(), -1}}).empty());
	EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), 0.5);
}

// Every query type and size, against checking every element by hand
TEST_F(Grid, MatchesBruteForce)
{
	std::mt19937_64 random(1234);
	auto uniform = [&](double low, double high) { return std::uniform_real_distribution<double>(low, high)(random); };
	auto anywhere = [&]() {
		double scale = uniform(0, 1) < 0.1 ? Far : 2e5;
		return Vector3d{uniform(-scale, scale), uniform(-scale, scale), uniform(-scale, scale)};
	};
	auto sized = [&](Vector3d center) {
		double size = std::pow(10.0, uniform(0, 5.5));
		Vector3d half{uniform(0, size), uniform(0, size), uniform(0, size)};
		return partition::Bounds{center - half, center + half};
	};

	struct Known
	{
		partition::Bounds padded;
		partition::ListMask lists;
		bool hidden;
		void* entity;
	};
	std::vector<Known> known;
	std::vector<int> ids(3000);

	for (int i = 0; i < 3000; ++i)
	{
		auto bounds = sized(anywhere());
		partition::ListMask lists = (i % 5 == 0) ? Trigger : Solid;
		auto handle = grid_.Create(&ids[i]);
		grid_.AddLists(handle, lists);
		grid_.Place(handle, bounds);
		if (i % 3 == 0)
		{
			bounds = sized(anywhere());
			grid_.Move(handle, bounds);
		}
		bool hidden = i % 17 == 0;
		grid_.SetHidden(handle, hidden);

		Vector3d pad{partition::Padding, partition::Padding, partition::Padding};
		known.push_back({{bounds.min - pad, bounds.max + pad}, lists, hidden, &ids[i]});
	}

	auto expected = [&](auto test) {
		std::set<void*> set;
		for (const auto& element : known)
		{
			if (!element.hidden && (element.lists & Solid) && test(element.padded))
				set.insert(element.entity);
		}
		return set;
	};

	for (int i = 0; i < 300; ++i)
	{
		auto box = sized(anywhere());
		ASSERT_EQ(Box(box), expected([&](const partition::Bounds& b) { return partition::Overlaps(b, box); })) << "box " << i;

		auto point = anywhere();
		ASSERT_EQ(Point(point), expected([&](const partition::Bounds& b) { return partition::Contains(b, point); })) << "point " << i;

		auto from = anywhere();
		auto to = uniform(0, 1) < 0.5 ? anywhere() : from + Vector3d{uniform(-60000, 60000), uniform(-60000, 60000), uniform(-60000, 60000)};
		double width = uniform(0, 1) < 0.5 ? 0.0 : uniform(0, 200);
		partition::Sweep sweep{from, to - from, {width, width, width}};
		ASSERT_EQ(Sweep(sweep), expected([&](const partition::Bounds& b) { return partition::Touches(sweep, b); })) << "sweep " << i;
	}
}
