#include "gmx/world/mesh_simplify.h"

#include <gtest/gtest.h>

#include <cmath>
#include <set>

namespace
{
	using gmx::math::Vector3d;
	using gmx::world::TriangleMesh;

	/// n by n quads of size each, from the origin, height(x, y) high, texels a unit apart. The left half in material 0, the
	/// right in material 1 when split
	template <class Height>
	TriangleMesh Grid(int n, double size, Height height, bool split = false)
	{
		TriangleMesh mesh;
		mesh.materials = {"a", "b"};
		for (int y = 0; y <= n; ++y)
		{
			for (int x = 0; x <= n; ++x)
			{
				gmx::world::MeshVertex vertex;
				vertex.position = Vector3d(x * size, y * size, height(x * size, y * size));
				vertex.texture[0] = x * size;
				vertex.texture[1] = y * size;
				mesh.vertices.push_back(vertex);
			}
		}
		auto at = [&](int x, int y) { return static_cast<std::uint32_t>(y * (n + 1) + x); };
		for (int y = 0; y < n; ++y)
		{
			for (int x = 0; x < n; ++x)
			{
				std::uint32_t material = split && x >= n / 2 ? 1 : 0;
				// clockwise seen from above
				mesh.triangles.push_back({{at(x, y), at(x + 1, y + 1), at(x + 1, y)}, material});
				mesh.triangles.push_back({{at(x, y), at(x, y + 1), at(x + 1, y + 1)}, material});
			}
		}
		return mesh;
	}

	double Flat(double, double) { return 0.0; }
}

TEST(MeshSimplify, AFlatGridBecomesAFewTriangles)
{
	auto mesh = Grid(32, 16.0, Flat);
	auto simplified = gmx::world::Simplify(mesh, 1.0, 0.0);
	EXPECT_LE(simplified.mesh.triangles.size(), 16u);
	EXPECT_LE(simplified.error, 1.0);
}

TEST(MeshSimplify, BumpsBiggerThanTheErrorStay)
{
	auto bumpy = [](double x, double y) { return 40.0 * std::sin(x / 50.0) * std::cos(y / 50.0); };
	auto mesh = Grid(32, 16.0, bumpy);
	auto fine = gmx::world::Simplify(mesh, 0.5, 0.0);
	auto coarse = gmx::world::Simplify(mesh, 20.0, 0.0);
	EXPECT_GT(fine.mesh.triangles.size(), coarse.mesh.triangles.size());
	EXPECT_GT(fine.mesh.triangles.size(), 200u);
	EXPECT_LE(coarse.error, 20.0);
}

TEST(MeshSimplify, VerticesOnTheGridStay)
{
	auto bumpy = [](double x, double y) { return 10.0 * std::sin(x / 30.0 + y / 40.0); };
	// 512 wide: the lines at 0, 256 and 512 keep every vertex
	auto mesh = Grid(32, 16.0, bumpy);
	auto simplified = gmx::world::Simplify(mesh, 50.0, 256.0);
	std::set<std::pair<double, double>> kept;
	for (const auto& vertex : simplified.mesh.vertices)
		kept.insert({vertex.position.x, vertex.position.y});
	for (const auto& vertex : mesh.vertices)
	{
		if (vertex.position.x == 0.0 || vertex.position.x == 256.0 || vertex.position.y == 512.0)
		{
			EXPECT_TRUE(kept.contains({vertex.position.x, vertex.position.y})) << vertex.position.x << " " << vertex.position.y;
		}
	}
}

TEST(MeshSimplify, MaterialsStayAndMeetClosed)
{
	auto mesh = Grid(32, 16.0, Flat, true);
	auto simplified = gmx::world::Simplify(mesh, 1.0, 0.0);
	std::set<std::uint32_t> materials;
	for (const auto& triangle : simplified.mesh.triangles)
		materials.insert(triangle.material);
	EXPECT_EQ(materials, (std::set<std::uint32_t>{0, 1}));
	// the seam's vertices are the same on both sides
	std::set<double> left, right;
	for (const auto& triangle : simplified.mesh.triangles)
	{
		for (auto v : triangle.vertices)
		{
			const auto& p = simplified.mesh.vertices[v].position;
			if (p.x == 256.0)
				(triangle.material == 0 ? left : right).insert(p.y);
		}
	}
	EXPECT_EQ(left, right);
}

TEST(MeshSimplify, SpecksSmallerThanTheErrorGo)
{
	auto mesh = Grid(8, 64.0, Flat);
	auto speck = Grid(1, 2.0, [](double, double) { return 300.0; });
	gmx::world::Append(mesh, speck);
	auto simplified = gmx::world::Simplify(mesh, 8.0, 0.0);
	for (const auto& vertex : simplified.mesh.vertices)
		EXPECT_LT(vertex.position.z, 1.0);
}
