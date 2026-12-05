#pragma once

#include "gmx/math/vector.h"
#include "gmx/partition/spatial_grid.h"

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Triangles in a BSP-insert beside its brushes, in its coordinates. Each has a material, and the material's
// $surfaceprop says what it's made of. Wound clockwise seen from the front, as Source's faces are.
// In a file they're the mesh lump, gmxbsp::MeshesLump

namespace gmx::world
{
	struct MeshVertex
	{
		math::Vector3d position;
		/// In texels, the same in meshes where they meet. Drawn less a material's TextureOrigins, so they can be large
		double texture[2] = {};
		/// How much of each of a four-way blend material's textures shows, 0 to 255. Other materials don't use it
		std::array<std::uint8_t, 4> blend{255, 0, 0, 0};
		/// How far its height moves to be on the next coarser detail's ground, in far cells. Not in the mesh lump
		double morph = 0.0;
		/// How much of the sun gets past the ground around it, in far cells. Not in the mesh lump
		float sun = 1.0f;
	};

	struct MeshTriangle
	{
		std::array<std::uint32_t, 3> vertices{};
		/// In the mesh's materials
		std::uint32_t material = 0;
	};

	struct TriangleMesh
	{
		std::vector<MeshVertex> vertices;
		std::vector<MeshTriangle> triangles;
		std::vector<std::string> materials;

		bool Empty() const { return triangles.empty(); }

		/// Added the first time
		std::uint32_t Material(std::string_view name);
	};

	/// from's triangles added to to, moved by offset
	void Append(TriangleMesh& to, const TriangleMesh& from, const math::Vector3d& offset = {});

	/// Nullopt without vertices
	std::optional<partition::Bounds> BoundsOf(const TriangleMesh& mesh);

	/// Unit length, out of its front. Zero for one without area
	math::Vector3d TriangleNormal(const TriangleMesh& mesh, const MeshTriangle& triangle);

	/// The normals of the triangles around each vertex, weighted by their areas. around's triangles count at the
	/// vertices in the same place as theirs, as a neighbouring chunk's do at its edges: around's positions less
	/// aroundOrigin, to within a 256th of a unit. Its triangles from skip.first up to skip.second are left out
	std::vector<math::Vector3d> VertexNormals(const TriangleMesh& mesh, const TriangleMesh* around = nullptr,
		const math::Vector3d& aroundOrigin = {}, std::pair<std::size_t, std::size_t> skip = {});

	/// Edges only one triangle has, as that triangle and the edge's first corner in it: from vertices[k] to
	/// vertices[(k + 1) % 3]
	std::vector<std::pair<std::uint32_t, int>> OpenEdges(const TriangleMesh& mesh);

	/// Open edges along a line x or y = a multiple of grid: where a chunk's mesh meets its neighbours'. All of them without
	/// a grid
	std::vector<std::pair<std::uint32_t, int>> BorderEdges(const TriangleMesh& mesh, double grid);

	/// The mesh with walls depth deep hung straight down from its border edges, facing both ways. For drawing only: they
	/// hide the cracks where meshes of different detail meet
	TriangleMesh WithSkirts(const TriangleMesh& mesh, double depth, double grid = 0.0);

	std::vector<std::uint8_t> MeshLumpOf(const TriangleMesh& mesh);
	std::expected<TriangleMesh, std::string> MeshFromLump(std::span<const std::uint8_t> lump);
}
