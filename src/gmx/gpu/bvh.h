#pragma once

#include "gmx/math/vector.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// A bounding volume hierarchy over triangles, laid out flat for a GPU to walk: binned SAH, up to four triangles a leaf.
// A node's children are next to each other, the first at its index

namespace gmx::gpu
{
	struct BvhNode
	{
		math::Vector3f min;
		/// A leaf's first triangle, else its first child
		std::uint32_t first = 0;
		math::Vector3f max;
		/// Triangles in a leaf, 0 for a node with children
		std::uint32_t count = 0;
	};
	static_assert(sizeof(BvhNode) == 32);

	/// A triangle as Moller-Trumbore takes it
	struct BvhTriangle
	{
		math::Vector3f a;
		/// The index it was given at
		std::uint32_t index = 0;
		math::Vector3f ab;
		std::uint32_t unused0 = 0;
		math::Vector3f ac;
		std::uint32_t unused1 = 0;
	};
	static_assert(sizeof(BvhTriangle) == 48);

	struct Bvh
	{
		std::vector<BvhNode> nodes;
		/// In leaf order
		std::vector<BvhTriangle> triangles;
	};

	/// Three corners a triangle
	Bvh BuildBvh(std::span<const math::Vector3f> corners);

	struct BvhHit
	{
		float distance = 0.0f;
		std::uint32_t triangle = 0;
	};

	/// On the CPU, the way the GPU walks it. Triangles from skipFrom on aren't hit. direction is a unit vector
	std::optional<BvhHit> Closest(const Bvh& bvh, const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance,
		std::uint32_t skipFrom = UINT32_MAX);
}
