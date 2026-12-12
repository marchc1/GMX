#pragma once

#include "gmx/level/level.h"
#include "gmx/math/vector.h"

#include <cstdint>

// Traces through a GMX map's world, as CM_BoxTrace goes through a BSP's brushes: the box is clipped against each convex
// piece by its planes and bevels the way CM_ClipBoxToBrush does it, the heightfield's cells are prisms solid down from
// the ground, a colliding mesh's triangles are slabs MeshSlab thick behind their fronts, and a sea is a box of water.
// The nearest hit wins. Only what has contents in the mask is seen.
// Instances aren't traced here

namespace gmx::level
{
	/// How deep under the ground its cells' prisms reach
	inline constexpr double GroundDepth = 512.0;

	struct TraceResult
	{
		double fraction = 1.0;
		math::Vector3d normal;
		/// normal . point = distance on the plane hit, in the world
		double distance = 0.0;
		std::uint32_t contents = 0;
		/// MATERIALS, NoIndex for none
		std::uint32_t material = gmxmap::NoIndex;
		bool startSolid = false;
		bool allSolid = false;
		double fractionLeftSolid = 0.0;
	};

	/// The part of a sweep, as fractions of it, that can reach the level's tiles and ground. False when none can. Seas
	/// aren't in it
	bool SweepWithin(const Level& level, const math::Vector3d& start, const math::Vector3d& delta, const math::Vector3d& extents, double& enter,
		double& leave);

	/// How many pieces about a tile long, or as long as the box of half size extents is wide, the part of a sweep from
	/// enter to leave is walked in
	int PiecesOf(const Level& level, const math::Vector3d& delta, double enter, double leave, const math::Vector3d& extents);

	/// A box of half size extents from start, the box's center, by delta. Zero extents is a ray
	TraceResult Trace(const Level& level, const math::Vector3d& start, const math::Vector3d& delta, const math::Vector3d& extents,
		std::uint32_t mask);

	/// The contents at a point, as CM_PointContents gives them
	std::uint32_t PointContents(const Level& level, const math::Vector3d& point);
}
