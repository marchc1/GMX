#pragma once

#include "gmx/math/vector.h"
#include "gmx/partition/spatial_grid.h"
#include "gmx/world/triangle_mesh.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

// Boxes swept through a mesh's triangles, as the engine sweeps them through brushes: a hit stops DIST_EPSILON short,
// measured along its normal. Triangles block from both sides

namespace gmx::world
{
	/// CM's DIST_EPSILON
	inline constexpr double TraceEpsilon = 0.03125;

	struct MeshHit
	{
		double fraction = 1.0;
		/// Against the sweep, unit length
		math::Vector3d normal;
		/// The plane the box stopped on: normal . point = distance for the triangle's nearest point along normal
		double distance = 0.0;
		std::uint32_t triangle = 0;
		/// The box was already in the triangle, and moving further in or not at all
		bool startSolid = false;
	};

	class MeshTraceTree
	{
	public:
		explicit MeshTraceTree(std::shared_ptr<const TriangleMesh> mesh);

		/// The first triangle a box of half sizes extents touches moving from start by delta. Zero extents is a ray
		std::optional<MeshHit> Sweep(const math::Vector3d& start, const math::Vector3d& delta, const math::Vector3d& extents) const;

		const TriangleMesh& Mesh() const { return *mesh_; }
		std::size_t Bytes() const;

	private:
		struct Node
		{
			partition::Bounds bounds;
			/// Leaves: the first of count triangles in order_. Others: count is 0 and first is the second child, the first
			/// being the next node
			std::uint32_t first = 0;
			std::uint32_t count = 0;
		};

		std::uint32_t Build(std::uint32_t begin, std::uint32_t end, std::vector<partition::Bounds>& boxes,
			std::vector<math::Vector3d>& centres);

		std::shared_ptr<const TriangleMesh> mesh_;
		std::vector<std::uint32_t> order_;
		std::vector<Node> nodes_;
	};
}
