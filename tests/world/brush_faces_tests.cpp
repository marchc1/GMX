#include "gmx/world/boxes.h"
#include "gmx/world/brush_faces.h"
#include "gmx/world/face_mesh.h"

#include <gtest/gtest.h>

using namespace gmx;
using namespace gmx::world;

namespace
{
	double Area(const std::vector<math::Vector3d>& points)
	{
		math::Vector3d sum{};
		for (std::size_t i = 1; i + 1 < points.size(); ++i)
			sum = sum + math::Cross(points[i] - points[0], points[i + 1] - points[0]);
		return math::Length(sum) * 0.5;
	}

	BrushSide Grass()
	{
		BrushSide side;
		side.material = "nature/grass";
		return side;
	}
}

TEST(BrushFaces, BoxDrawsOnlyItsTop)
{
	Brush brush = BoxBrush({{0.0, 0.0, -64.0}, {128.0, 256.0, 0.0}}, Grass(), "tools/toolsnodraw");
	auto faces = FacesOf({&brush, 1});
	ASSERT_EQ(faces.size(), 1u);
	const auto& top = faces[0];
	EXPECT_EQ(top.side->material, "nature/grass");
	ASSERT_EQ(top.points.size(), 4u);
	EXPECT_NEAR(Area(top.points), 128.0 * 256.0, 1e-6);
	for (const auto& point : top.points)
		EXPECT_NEAR(point.z, 0.0, 1e-9);
	// clockwise seen from above
	auto turn = math::Cross(top.points[1] - top.points[0], top.points[2] - top.points[0]);
	EXPECT_LT(turn.z, 0.0);
}

TEST(BrushFaces, SlopedSideIsCutByTheOthers)
{
	Brush brush = BoxBrush({{0.0, 0.0, 0.0}, {100.0, 100.0, 100.0}}, Grass(), "tools/toolsnodraw");
	// a 45 degree slope across the top: x + z <= 150
	BrushSide slope = Grass();
	slope.normal = math::Normalized(math::Vector3d{1.0, 0.0, 1.0});
	slope.distance = 150.0 / std::sqrt(2.0);
	brush.sides.push_back(slope);
	auto faces = FacesOf({&brush, 1});
	ASSERT_EQ(faces.size(), 2u);
	for (const auto& face : faces)
	{
		for (const auto& point : face.points)
			EXPECT_LE(point.x + point.z, 150.0 + 1e-6);
	}
}

TEST(BrushFaces, OutsideColumnKeepsTheRest)
{
	Brush brush = BoxBrush({{0.0, 0.0, -64.0}, {100.0, 100.0, 0.0}}, Grass(), "tools/toolsnodraw");
	auto faces = FacesOf({&brush, 1});
	ASSERT_EQ(faces.size(), 1u);
	auto pieces = OutsideColumn(faces[0], {{25.0, 25.0, -1e9}, {75.0, 75.0, 1e9}});
	double area = 0.0;
	for (const auto& piece : pieces)
	{
		area += Area(piece.points);
		auto turn = math::Cross(piece.points[1] - piece.points[0], piece.points[2] - piece.points[0]);
		EXPECT_LT(turn.z, 0.0);
	}
	EXPECT_NEAR(area, 100.0 * 100.0 - 50.0 * 50.0, 1e-6);
	EXPECT_TRUE(OutsideColumn(faces[0], {{-10.0, -10.0, -1e9}, {110.0, 110.0, 1e9}}).empty());
	auto untouched = OutsideColumn(faces[0], {{200.0, 200.0, -1e9}, {300.0, 300.0, 1e9}});
	ASSERT_EQ(untouched.size(), 1u);
	EXPECT_NEAR(Area(untouched[0].points), 100.0 * 100.0, 1e-6);
}

TEST(FaceMesh, BatchPerMaterialRelativeToTheOrigin)
{
	std::vector<Brush> brushes{
		BoxBrush({{1e7, 1e7, -64.0}, {1e7 + 512.0, 1e7 + 512.0, 0.0}}, Grass(), "tools/toolsnodraw"),
		BoxBrush({{1e7 + 512.0, 1e7, -64.0}, {1e7 + 1024.0, 1e7 + 512.0, 0.0}}, Grass(), "tools/toolsnodraw"),
	};
	auto faces = FacesOf(brushes);
	auto mesh = FaceMesh(faces, {1e7, 1e7, -64.0}, nullptr);
	ASSERT_EQ(mesh.batches.size(), 1u);
	ASSERT_EQ(mesh.pages.size(), 1u);
	EXPECT_EQ(mesh.batches[0].vertices.size(), 8u);
	EXPECT_EQ(mesh.batches[0].indices.size(), 12u);
	for (const auto& vertex : mesh.batches[0].vertices)
	{
		EXPECT_LE(std::abs(vertex.position.x), 1024.0f);
		EXPECT_FLOAT_EQ(vertex.position.z, 64.0f);
		EXPECT_LT(std::abs(vertex.base[0]), TextureOrigins::Period + 5000.0f);
	}
	EXPECT_FLOAT_EQ(mesh.pages[0].texels[0].x, 1.0f);
}
