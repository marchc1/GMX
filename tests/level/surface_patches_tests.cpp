#include "gmx/level/surface_patches.h"

#include "level/test_level.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>

namespace gmx::level
{
	namespace
	{
		/// A box from min to max as six planes, each keeping its inside
		std::array<ClipPlane, 6> BoxPlanes(const math::Vector3d& min, const math::Vector3d& max)
		{
			return {ClipPlane{{1, 0, 0}, -min.x}, ClipPlane{{-1, 0, 0}, max.x}, ClipPlane{{0, 1, 0}, -min.y}, ClipPlane{{0, -1, 0}, max.y},
				ClipPlane{{0, 0, 1}, -min.z}, ClipPlane{{0, 0, -1}, max.z}};
		}

		double Area(const Patch& patch)
		{
			double area = 0.0;
			for (std::size_t v = 0; v + 2 < patch.vertices.size(); v += 3)
			{
				auto a = patch.vertices[v].position, b = patch.vertices[v + 1].position, c = patch.vertices[v + 2].position;
				area += math::Length(math::Cross(b - a, c - a)) * 0.5;
			}
			return area;
		}
	}

	TEST(SurfacePatches, GroundCutToTheBox)
	{
		auto level = test::MakeLevel();
		ASSERT_TRUE(level);
		LightLayout light;
		math::Vector3d min{-150, -150, -110}, max{150, 150, -90};
		auto planes = BoxPlanes(min, max);
		auto patches = ClipSurfaces(*level, light, {min, max}, planes, {0, 0, 1}, 0.5);
		ASSERT_EQ(patches.size(), 1u);
		EXPECT_NEAR(Area(patches[0]), 300.0 * 300.0, 1e-6);
		for (const auto& vertex : patches[0].vertices)
		{
			EXPECT_NEAR(vertex.position.z, -100.0, 1e-9);
			EXPECT_GE(vertex.position.x, min.x - 1e-9);
			EXPECT_LE(vertex.position.x, max.x + 1e-9);
		}
		for (const auto& normal : patches[0].normals)
			EXPECT_NEAR(normal.z, 1.0f, 1e-6f);
	}

	TEST(SurfacePatches, FacingAwayIsLeftOut)
	{
		auto level = test::MakeLevel();
		ASSERT_TRUE(level);
		LightLayout light;
		math::Vector3d min{-150, -150, -110}, max{150, 150, -90};
		auto planes = BoxPlanes(min, max);
		EXPECT_TRUE(ClipSurfaces(*level, light, {min, max}, planes, {0, 0, -1}, 0.0).empty());
	}

	TEST(SurfacePatches, MeshesAndTheirLight)
	{
		auto level = test::MakeLevel(true);
		ASSERT_TRUE(level);
		LightLayout light;
		light.meshes = {LightPlace{0, 100.0, 200.0, 0}};
		light.pageSizes = {{1000, 1000}};
		// over the ramp's middle, above the ground
		math::Vector3d min{1050, 1050, -50}, max{1150, 1150, 200};
		auto planes = BoxPlanes(min, max);
		auto patches = ClipSurfaces(*level, light, {min, max}, planes, {0, 0, 1}, 0.5);
		ASSERT_EQ(patches.size(), 1u);
		EXPECT_EQ(patches[0].page, 0);
		// 100 by 100 across, rising 50 over its 100: the slope's length
		EXPECT_NEAR(Area(patches[0]), 100.0 * std::sqrt(100.0 * 100.0 + 50.0 * 50.0), 1e-6);
		for (const auto& vertex : patches[0].vertices)
			EXPECT_GE(vertex.lightmap[0], 100.0f / 1000.0f);
	}

	TEST(SurfacePatches, NearestNormal)
	{
		auto level = test::MakeLevel(true);
		ASSERT_TRUE(level);
		auto ground = NearestSurfaceNormal(*level, {-300, -300, -98}, 16.0);
		ASSERT_TRUE(ground);
		EXPECT_NEAR(ground->z, 1.0, 1e-9);
		auto ramp = NearestSurfaceNormal(*level, {1100, 1100, 52}, 16.0);
		ASSERT_TRUE(ramp);
		EXPECT_NEAR(ramp->y, -0.4472136, 1e-6);
		EXPECT_FALSE(NearestSurfaceNormal(*level, {-300, -300, 500}, 16.0));
	}
}
