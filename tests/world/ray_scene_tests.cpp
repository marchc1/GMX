#include "gmx/world/ray_scene.h"

#include <gtest/gtest.h>

#include <cmath>
#include <optional>
#include <random>
#include <vector>

using namespace gmx;
using namespace gmx::world;

namespace
{
	/// Möller-Trumbore on every triangle
	std::optional<RayHit> BruteForce(const std::vector<math::Vector3f>& corners, const math::Vector3f& o, const math::Vector3f& d, float limit)
	{
		std::optional<RayHit> best;
		for (std::size_t i = 0; i < corners.size() / 3; ++i)
		{
			const auto& a = corners[i * 3];
			math::Vector3f e1{corners[i * 3 + 1].x - a.x, corners[i * 3 + 1].y - a.y, corners[i * 3 + 1].z - a.z};
			math::Vector3f e2{corners[i * 3 + 2].x - a.x, corners[i * 3 + 2].y - a.y, corners[i * 3 + 2].z - a.z};
			math::Vector3f p{d.y * e2.z - d.z * e2.y, d.z * e2.x - d.x * e2.z, d.x * e2.y - d.y * e2.x};
			float det = e1.x * p.x + e1.y * p.y + e1.z * p.z;
			if (std::abs(det) < 1e-12f)
				continue;
			math::Vector3f s{o.x - a.x, o.y - a.y, o.z - a.z};
			float u = (s.x * p.x + s.y * p.y + s.z * p.z) / det;
			math::Vector3f q{s.y * e1.z - s.z * e1.y, s.z * e1.x - s.x * e1.z, s.x * e1.y - s.y * e1.x};
			float v = (d.x * q.x + d.y * q.y + d.z * q.z) / det;
			float t = (e2.x * q.x + e2.y * q.y + e2.z * q.z) / det;
			if (u < 0 || v < 0 || u + v > 1 || t <= 0 || t >= limit || (best && t >= best->distance))
				continue;
			best = RayHit{t, static_cast<std::uint32_t>(i)};
		}
		return best;
	}
}

TEST(RayScene, EmptySceneHitsNothing)
{
	RayScene scene({});
	EXPECT_FALSE(scene.Occluded({0, 0, 0}, {0, 0, 1}, 100.0f));
	EXPECT_FALSE(scene.Closest({0, 0, 0}, {0, 0, 1}, 100.0f));
}

TEST(RayScene, FloorAboveAndBelow)
{
	// a 200 square at z 10, and one at z 50
	std::vector<math::Vector3f> corners{{-100, -100, 10}, {100, -100, 10}, {100, 100, 10}, {-100, -100, 10}, {100, 100, 10}, {-100, 100, 10},
		{-100, -100, 50}, {100, -100, 50}, {100, 100, 50}, {-100, -100, 50}, {100, 100, 50}, {-100, 100, 50}};
	RayScene scene(corners);
	auto hit = scene.Closest({5, 5, 0}, {0, 0, 1}, 1000.0f);
	ASSERT_TRUE(hit);
	EXPECT_NEAR(hit->distance, 10.0f, 1e-4);
	EXPECT_LT(hit->triangle, 2u);
	EXPECT_FALSE(scene.Occluded({5, 5, 0}, {0, 0, 1}, 9.0f));
	EXPECT_TRUE(scene.Occluded({5, 5, 0}, {0, 0, 1}, 11.0f));
	EXPECT_FALSE(scene.Occluded({5, 5, 0}, {0, 0, -1}, 1000.0f));
	auto between = scene.Closest({5, 5, 20}, {0, 0, 1}, 1000.0f);
	ASSERT_TRUE(between);
	EXPECT_NEAR(between->distance, 30.0f, 1e-4);
	EXPECT_GE(between->triangle, 2u);
}

TEST(RayScene, PropsCanBeSeenThrough)
{
	// the floor at z 10 a prop's, the one at z 50 solid, the props given last
	std::vector<math::Vector3f> corners{{-100, -100, 50}, {100, -100, 50}, {100, 100, 50}, {-100, -100, 50}, {100, 100, 50}, {-100, 100, 50},
		{-100, -100, 10}, {100, -100, 10}, {100, 100, 10}, {-100, -100, 10}, {100, 100, 10}, {-100, 100, 10}};
	RayScene scene(corners, 2);
	EXPECT_TRUE(scene.Occluded({5, 5, 0}, {0, 0, 1}, 20.0f));
	EXPECT_FALSE(scene.Occluded({5, 5, 0}, {0, 0, 1}, 20.0f, false));
	EXPECT_TRUE(scene.Occluded({5, 5, 0}, {0, 0, 1}, 60.0f, false));
	auto hit = scene.Closest({5, 5, 0}, {0, 0, 1}, 1000.0f);
	ASSERT_TRUE(hit);
	EXPECT_GE(hit->triangle, 2u);
	auto above = scene.Closest({5, 5, 20}, {0, 0, 1}, 1000.0f);
	ASSERT_TRUE(above);
	EXPECT_LT(above->triangle, 2u);
}

TEST(RayScene, MatchesBruteForceOnRandomTriangles)
{
	std::mt19937 random(7);
	std::uniform_real_distribution<float> place(-500.0f, 500.0f), size(-40.0f, 40.0f);
	std::vector<math::Vector3f> corners;
	for (int i = 0; i < 3000; ++i)
	{
		math::Vector3f c{place(random), place(random), place(random)};
		for (int k = 0; k < 3; ++k)
			corners.push_back({c.x + size(random), c.y + size(random), c.z + size(random)});
	}
	RayScene scene(corners);
	std::normal_distribution<float> dir(0.0f, 1.0f);
	int hits = 0;
	for (int r = 0; r < 2000; ++r)
	{
		math::Vector3f o{place(random), place(random), place(random)};
		math::Vector3f d{dir(random), dir(random), dir(random)};
		float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
		d = {d.x / len, d.y / len, d.z / len};
		auto expected = BruteForce(corners, o, d, 2000.0f);
		auto got = scene.Closest(o, d, 2000.0f);
		ASSERT_EQ(expected.has_value(), got.has_value());
		EXPECT_EQ(scene.Occluded(o, d, 2000.0f), expected.has_value());
		if (expected)
		{
			++hits;
			EXPECT_NEAR(got->distance, expected->distance, 1e-3);
			EXPECT_EQ(got->triangle, expected->triangle);
		}
	}
	EXPECT_GT(hits, 100);
}
