#pragma once

#include "gmx/math/vector.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

// Triangles to trace rays against, for lighting: a bounding volume hierarchy built once, then read from any thread.
// In float, so in one map's own coordinates

namespace gmx::world
{
	struct RayHit
	{
		float distance = 0.0f;
		std::uint32_t triangle = 0;
	};

	class RayScene
	{
	public:
		/// Three corners a triangle
		explicit RayScene(std::span<const math::Vector3f> corners);

		std::size_t Triangles() const { return triangles_.size(); }

		/// Whether anything is hit between origin and origin + direction * maxDistance. direction is a unit vector
		bool Occluded(const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance) const;

		/// The nearest hit, by the index of its triangle as given
		std::optional<RayHit> Closest(const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance) const;

	private:
		struct Triangle
		{
			math::Vector3f a;
			math::Vector3f edge1;
			math::Vector3f edge2;
			std::uint32_t index = 0;
		};

		struct Node
		{
			math::Vector3f mins;
			math::Vector3f maxs;
			/// Inner: the first child (the second is next to it), leaf: the first triangle
			std::uint32_t offset = 0;
			/// 0 for an inner node
			std::uint32_t count = 0;
		};

		template <bool AnyHit>
		std::optional<RayHit> Trace(const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance) const;

		std::vector<Triangle> triangles_;
		std::vector<Node> nodes_;
	};
}
