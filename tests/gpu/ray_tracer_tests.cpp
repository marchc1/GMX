#include "gmx/gpu/bvh.h"
#include "gmx/gpu/ray_tracer.h"
#include "gmx/world/ray_scene.h"

#include <gtest/gtest.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <random>

using namespace gmx;

namespace
{
	math::Vector3f Plus(const math::Vector3f& a, const math::Vector3f& b)
	{
		return {a.x + b.x, a.y + b.y, a.z + b.z};
	}

	float LengthOf(const math::Vector3f& v)
	{
		return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
	}

	/// A ground and random triangles over it
	std::vector<math::Vector3f> Scene(std::mt19937& random, int count)
	{
		std::uniform_real_distribution<float> place(-2000.0f, 2000.0f), size(-150.0f, 150.0f);
		std::vector<math::Vector3f> corners{{-4000, -4000, 0}, {4000, -4000, 0}, {4000, 4000, 0}, {-4000, -4000, 0}, {4000, 4000, 0}, {-4000, 4000, 0}};
		for (int i = 0; i < count; ++i)
		{
			math::Vector3f at{place(random), place(random), std::abs(place(random)) * 0.25f};
			for (int k = 0; k < 3; ++k)
				corners.push_back(Plus(at, {size(random), size(random), size(random)}));
		}
		return corners;
	}

	std::vector<gpu::Ray> Rays(std::mt19937& random, int count)
	{
		std::uniform_real_distribution<float> place(-2500.0f, 2500.0f), unit(-1.0f, 1.0f);
		std::vector<gpu::Ray> rays;
		for (int i = 0; i < count; ++i)
		{
			math::Vector3f direction{unit(random), unit(random), unit(random)};
			if (LengthOf(direction) < 0.1f)
				direction = {0.0f, 0.0f, -1.0f};
			float length = LengthOf(direction);
			direction = {direction.x / length, direction.y / length, direction.z / length};
			gpu::Ray ray;
			ray.origin = {place(random), place(random), std::abs(place(random)) * 0.3f + 1.0f};
			ray.direction = direction;
			ray.maxDistance = 3000.0f;
			ray.props = static_cast<std::uint32_t>(i & 1);
			rays.push_back(ray);
		}
		return rays;
	}
}

TEST(Bvh, FindsWhatEmbreeFinds)
{
	if (!world::RayTracingAvailable())
		GTEST_SKIP() << "no embree4.dll";
	std::mt19937 random(7);
	auto corners = Scene(random, 3000);
	std::size_t propsFrom = corners.size() / 3 - 500;
	world::RayScene embree(corners, propsFrom);
	auto bvh = gpu::BuildBvh(corners);
	auto rays = Rays(random, 20000);
	int hits = 0, differ = 0;
	for (const auto& ray : rays)
	{
		auto ours = gpu::Closest(bvh, ray.origin, ray.direction, ray.maxDistance, ray.props ? UINT32_MAX : static_cast<std::uint32_t>(propsFrom));
		bool theirs = embree.Occluded(ray.origin, ray.direction, ray.maxDistance, ray.props != 0);
		hits += ours.has_value();
		differ += ours.has_value() != theirs;
		if (ray.props)
		{
			auto closest = embree.Closest(ray.origin, ray.direction, ray.maxDistance);
			if (ours && closest && ours->triangle != closest->triangle)
				++differ;
		}
	}
	EXPECT_GT(hits, 5000);
	// edges and corners can go either way
	EXPECT_LT(differ, 10);
}

TEST(RayTracer, TracesAsTheBvhDoes)
{
	if (!gpu::RayTracingAvailable())
		GTEST_SKIP() << gpu::RayTracingDevice();
	std::mt19937 random(11);
	auto corners = Scene(random, 20000);
	std::size_t propsFrom = corners.size() / 3 - 4000;
	auto built = std::chrono::steady_clock::now();
	auto bvh = gpu::BuildBvh(corners);
	std::printf("BVH of %zu triangles in %.1f ms\n", corners.size() / 3,
		std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - built).count());
	auto tracer = gpu::RayTracer::Make(corners, propsFrom);
	ASSERT_TRUE(tracer);
	auto rays = Rays(random, 200000);

	std::vector<gpu::Hit> closest(rays.size());
	std::vector<std::uint8_t> occluded(rays.size());
	ASSERT_TRUE(tracer->Closest(rays, closest));
	auto start = std::chrono::steady_clock::now();
	ASSERT_TRUE(tracer->Occluded(rays, occluded));
	ASSERT_TRUE(tracer->Closest(rays, closest));
	double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	std::printf("%s: %zu rays twice in %.1f ms, %.0f M rays/s\n", gpu::RayTracingDevice().c_str(), rays.size(), seconds * 1000.0,
		rays.size() * 2 / seconds / 1e6);

	int hits = 0, differ = 0;
	for (std::size_t i = 0; i < rays.size(); ++i)
	{
		const auto& ray = rays[i];
		auto expected = gpu::Closest(bvh, ray.origin, ray.direction, ray.maxDistance, ray.props ? UINT32_MAX : static_cast<std::uint32_t>(propsFrom));
		hits += expected.has_value();
		if (expected.has_value() != (closest[i].triangle != gpu::NoHit) || expected.has_value() != (occluded[i] != 0))
			++differ;
		else if (expected && (expected->triangle != closest[i].triangle || std::abs(expected->distance - closest[i].distance) > 0.01f))
			++differ;
	}
	EXPECT_GT(hits, 50000);
	EXPECT_LT(differ, 20);
}
