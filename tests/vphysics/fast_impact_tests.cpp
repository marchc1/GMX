#include "gmx/vphysics/fast_impact.h"

#include <gtest/gtest.h>

using gmx::math::Vector3d;
using gmx::vphysics::CorrectFastApproach;
using gmx::vphysics::ImpactBody;

namespace
{
	constexpr double Psi = 0.015;
	const Vector3d Normal{-1.0, 0.0, 0.0};

	ImpactBody Box(Vector3d linear, Vector3d angular = {})
	{
		return {.linear = linear, .angular = angular, .inverseMass = 1.0 / 1000.0, .radius = 0.92, .movable = true};
	}

	ImpactBody World()
	{
		return {.inverseMass = 0.0, .radius = 1000.0, .movable = false};
	}

	double Closing(const Vector3d& v0, const Vector3d& v1)
	{
		return -gmx::math::Dot(Normal, v1 - v0);
	}
}

TEST(FastImpact, LeavesNormalSpeedsAlone)
{
	// head-on at the stock 4000 in/s limit, with IVP's usual 32% left closing
	auto corrected = CorrectFastApproach({Box({-101.6, 0, 0}), Box({101.6, 0, 0})}, {Box({-32.5, 0, 0}), Box({32.5, 0, 0})}, Normal, 0.5, Psi);
	EXPECT_FALSE(corrected);
}

TEST(FastImpact, FinishesFastHeadOn)
{
	// head-on at 67,520 in/s, with IVP leaving the centres closing at 1081 m/s
	std::array<ImpactBody, 2> before = {Box({-1715, 0, 0}), Box({1715, 0, 0})};
	std::array<ImpactBody, 2> after = {Box({-540.5, 0, 0}, {0, 0, 900}), Box({540.5, 0, 0}, {0, 0, -900})};

	auto corrected = CorrectFastApproach(before, after, Normal, 0.5, Psi);
	ASSERT_TRUE(corrected);

	const auto& v = *corrected;
	EXPECT_NEAR(Closing(v[0].linear, v[1].linear), -0.5 * 3430.0, 1e-6);
	EXPECT_NEAR(v[0].linear.x, -v[1].linear.x, 1e-9);
	EXPECT_EQ(v[0].angular, before[0].angular);
	EXPECT_EQ(v[1].angular, before[1].angular);
}

TEST(FastImpact, KeepsMomentum)
{
	std::array<ImpactBody, 2> before = {Box({-1715, 30, 0}), Box({1715, 0, -20})};
	std::array<ImpactBody, 2> after = {Box({-540.5, 30, 0}), Box({540.5, 0, -20})};
	after[1].inverseMass = 1.0 / 3000.0;

	auto corrected = CorrectFastApproach(before, after, Normal, 0.3, Psi);
	ASSERT_TRUE(corrected);

	Vector3d momentumAfter = after[0].linear * 1000.0 + after[1].linear * 3000.0;
	Vector3d momentumCorrected = (*corrected)[0].linear * 1000.0 + (*corrected)[1].linear * 3000.0;
	EXPECT_NEAR(momentumCorrected.x, momentumAfter.x, 1e-6);
	EXPECT_NEAR(momentumCorrected.y, momentumAfter.y, 1e-6);
	EXPECT_NEAR(momentumCorrected.z, momentumAfter.z, 1e-6);
}

TEST(FastImpact, OnlyMovesTheMovableSide)
{
	// a box falling into the world at 100,000 in/s; the normal points from the world up to the box
	std::array<ImpactBody, 2> before = {World(), Box({0, 0, -2540})};
	std::array<ImpactBody, 2> after = {World(), Box({0, 0, -1700})};
	const Vector3d normal{0.0, 0.0, 1.0};

	auto corrected = CorrectFastApproach(before, after, normal, 0.2, Psi);
	ASSERT_TRUE(corrected);

	EXPECT_EQ((*corrected)[0].linear, Vector3d{});
	EXPECT_NEAR((*corrected)[1].linear.z, 0.2 * 2540.0, 1e-6);
}

TEST(FastImpact, VanillaClosingSpeedsAreLeftAlone)
{
	// small props at 3500 in/s each would trip the radius test, but that's within what stock can produce
	ImpactBody prop = Box({});
	prop.radius = 0.264;
	std::array<ImpactBody, 2> before = {prop, prop};
	before[0].linear = {-88.9, 0, 0};
	before[1].linear = {88.9, 0, 0};
	std::array<ImpactBody, 2> after = before;
	after[0].linear = {-60, 0, 0};
	after[1].linear = {60, 0, 0};

	EXPECT_FALSE(CorrectFastApproach(before, after, Normal, 0.5, Psi));
}

TEST(FastImpact, SeparatingIsLeftAlone)
{
	auto corrected = CorrectFastApproach({Box({1715, 0, 0}), Box({-1715, 0, 0})}, {Box({1715, 0, 0}), Box({-1715, 0, 0})}, Normal, 0.5, Psi);
	EXPECT_FALSE(corrected);
}

TEST(FastImpact, NothingMovable)
{
	auto corrected = CorrectFastApproach({World(), World()}, {World(), World()}, Normal, 0.5, Psi);
	EXPECT_FALSE(corrected);
}
