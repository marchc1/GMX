#include "gmx/mirror/mirror.h"
#include "gmx/mirror/shadow_table.h"
#include "gmx/mirror/tally.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <string>
#include <vector>

using gmx::math::Vector3d;
using gmx::math::Vector3f;
namespace mirror = gmx::mirror;

namespace
{
	// float can't hold it: 2^30 + 0.25
	constexpr double Far = 1073741824.25;

	const mirror::Field Origin{"origin"};
}

TEST(Mirror, KeepsTheDoubleWhileTheFloatMatchesIt)
{
	double value = Far;
	float mirrored = mirror::Narrow(value);

	EXPECT_EQ(mirror::Resolve(value, mirrored), mirror::Resolution::Kept);
	EXPECT_EQ(value, Far);
}

TEST(Mirror, AdoptsAWriteToTheFloat)
{
	double value = Far;
	float mirrored = 12.5f;

	EXPECT_EQ(mirror::Resolve(value, mirrored), mirror::Resolution::Adopted);
	EXPECT_EQ(value, 12.5);
}

TEST(Mirror, StoreWritesBoth)
{
	Vector3d value;
	Vector3f mirrored;
	mirror::Store(value, mirrored, Vector3d{Far, -Far, 3.0});

	EXPECT_EQ(value, (Vector3d{Far, -Far, 3.0}));
	EXPECT_EQ(mirrored, (Vector3f{static_cast<float>(Far), static_cast<float>(-Far), 3.0f}));
	EXPECT_FALSE(mirror::Diverged(value, mirrored));
}

TEST(Mirror, ComparesBitsSoNanIsStableAndNegativeZeroCounts)
{
	double nan = std::numeric_limits<double>::quiet_NaN();
	float nanMirror = mirror::Narrow(nan);
	EXPECT_EQ(mirror::Resolve(nan, nanMirror), mirror::Resolution::Kept);

	double zero = 0.0;
	float negativeZero = -0.0f;
	EXPECT_EQ(mirror::Resolve(zero, negativeZero), mirror::Resolution::Adopted);
	EXPECT_TRUE(std::signbit(zero));
}

TEST(ShadowTable, StartsFromWhatTheFloatHolds)
{
	mirror::ShadowTable table;
	Vector3f origin{1.0f, 2.0f, 3.0f};
	table.Track(&origin, Origin, nullptr);

	EXPECT_EQ(table.Read(&origin), (Vector3d{1.0, 2.0, 3.0}));
}

TEST(ShadowTable, ConvertedWritesKeepFullPrecision)
{
	mirror::ShadowTable table;
	Vector3f origin;
	table.Track(&origin, Origin, nullptr);

	table.Write(&origin, {Far, Far, Far});

	EXPECT_EQ(table.Read(&origin), (Vector3d{Far, Far, Far}));
	EXPECT_EQ(origin.x, static_cast<float>(Far));
	EXPECT_EQ(table.Sweep(), 0u);
}

TEST(ShadowTable, AdoptsAnUnconvertedWriteOnRead)
{
	mirror::ShadowTable table;
	std::vector<mirror::Divergence> seen;
	table.OnDivergence([&](const mirror::Divergence& divergence) { seen.push_back(divergence); });

	int owner = 0;
	Vector3f origin;
	table.Track(&origin, Origin, &owner);
	table.Write(&origin, {Far, 0.0, 0.0});

	origin.x = 5.0f;

	EXPECT_EQ(table.Read(&origin), (Vector3d{5.0, 0.0, 0.0}));
	ASSERT_EQ(seen.size(), 1u);
	EXPECT_EQ(seen[0].mirror, &origin);
	EXPECT_EQ(seen[0].field, &Origin);
	EXPECT_EQ(seen[0].owner, &owner);
	EXPECT_EQ(seen[0].before, (Vector3d{Far, 0.0, 0.0}));
	EXPECT_EQ(seen[0].written, (Vector3f{5.0f, 0.0f, 0.0f}));
}

TEST(ShadowTable, SweepFindsWritesNothingRead)
{
	mirror::ShadowTable table;
	int seen = 0;
	table.OnDivergence([&](const mirror::Divergence&) { ++seen; });

	Vector3f a, b, c;
	table.Track(&a, Origin, nullptr);
	table.Track(&b, Origin, nullptr);
	table.Track(&c, Origin, nullptr);

	a.y = 1.0f;
	c.z = 2.0f;

	EXPECT_EQ(table.Sweep(), 2u);
	EXPECT_EQ(seen, 2);
	EXPECT_EQ(table.Sweep(), 0u);
}

TEST(ShadowTable, ForgetsByFieldAndByOwner)
{
	mirror::ShadowTable table;
	int first = 0;
	int second = 0;
	Vector3f a, b, c;
	table.Track(&a, Origin, &first);
	table.Track(&b, Origin, &first);
	table.Track(&c, Origin, &second);

	table.Forget(&c);
	EXPECT_FALSE(table.Tracks(&c));

	table.ForgetOwner(&first);
	EXPECT_EQ(table.Size(), 0u);
}

TEST(ShadowTable, TrackingAgainMovesTheFieldToItsNewOwner)
{
	mirror::ShadowTable table;
	int old = 0;
	int current = 0;
	Vector3f a;
	table.Track(&a, Origin, &old);
	table.Track(&a, Origin, &current);

	table.ForgetOwner(&old);
	EXPECT_TRUE(table.Tracks(&a));

	table.ForgetOwner(&current);
	EXPECT_FALSE(table.Tracks(&a));
}

TEST(ShadowTable, UntrackedFloatsPassThrough)
{
	mirror::ShadowTable table;
	Vector3f origin{1.0f, 2.0f, 3.0f};

	EXPECT_EQ(table.Read(&origin), (Vector3d{1.0, 2.0, 3.0}));
	table.Write(&origin, {4.0, 5.0, 6.0});
	EXPECT_EQ(origin, (Vector3f{4.0f, 5.0f, 6.0f}));
	EXPECT_EQ(table.Size(), 0u);
}

TEST(Tally, RanksMostFrequentFirst)
{
	mirror::Tally<std::string> tally;
	tally.Add("rare");
	tally.Add("common", 5);
	tally.Add("middle", 2);

	auto ranked = tally.Ranked(2);
	ASSERT_EQ(ranked.size(), 2u);
	EXPECT_EQ(ranked[0], (std::pair<std::string, std::size_t>{"common", 5}));
	EXPECT_EQ(ranked[1], (std::pair<std::string, std::size_t>{"middle", 2}));
	EXPECT_EQ(tally.Total(), 8u);
	EXPECT_EQ(tally.Distinct(), 3u);
}

TEST(ShadowTable, AcceptKeepsTheGamesOwnRounding)
{
	mirror::ShadowTable table;
	int seen = 0;
	table.OnDivergence([&](const mirror::Divergence&) { ++seen; });

	Vector3f origin;
	table.Track(&origin, Origin, nullptr);

	// the game wrote its float for Far, one step off ours
	origin = {std::nextafter(static_cast<float>(Far), 0.0f), 0.0f, 0.0f};
	table.Accept(&origin, {Far, 0.0, 0.0});

	EXPECT_EQ(table.Read(&origin), (Vector3d{Far, 0.0, 0.0}));
	EXPECT_EQ(table.Sweep(), 0u);
	EXPECT_EQ(seen, 0);

	origin.x = 3.0f;
	EXPECT_EQ(table.Read(&origin), (Vector3d{3.0, 0.0, 0.0}));
	EXPECT_EQ(seen, 1);
}

TEST(ShadowTable, ExpectTakesTheWriteItWasToldAbout)
{
	mirror::ShadowTable table;
	int seen = 0;
	table.OnDivergence([&](const mirror::Divergence&) { ++seen; });

	Vector3f origin;
	table.Track(&origin, Origin, nullptr);

	Vector3d moved{Far + 1500.25, 0.0, 0.0};
	table.Expect(&origin, mirror::Narrow(moved), moved);
	EXPECT_EQ(table.Read(&origin), (Vector3d{}));
	origin = mirror::Narrow(moved);
	EXPECT_EQ(table.Read(&origin), moved);
	EXPECT_EQ(seen, 0);

	// anything else is an unconverted write
	table.Expect(&origin, mirror::Narrow(Vector3d{Far, 0.0, 0.0}), {Far, 0.0, 0.0});
	origin.x = 3.0f;
	EXPECT_EQ(table.Read(&origin), (Vector3d{3.0, 0.0, 0.0}));
	EXPECT_EQ(seen, 1);
}

TEST(ShadowTable, ExpectingTheFloatAlreadyThereTakesItNow)
{
	mirror::ShadowTable table;
	Vector3f origin{static_cast<float>(Far), 0.0f, 0.0f};
	table.Track(&origin, Origin, nullptr);

	// a step smaller than the float's spacing: the game's write leaves it as it is
	Vector3d moved{Far + 2.5, 0.0, 0.0};
	table.Expect(&origin, mirror::Narrow(moved), moved);
	EXPECT_EQ(table.Read(&origin), moved);
}
