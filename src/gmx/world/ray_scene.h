#pragma once

#include "gmx/math/vector.h"

#include <cstdint>
#include <optional>
#include <span>

struct RTCSceneTy;

// Triangles to trace rays against, for lighting: Embree's bounding volume hierarchy, built once, then read from any
// thread. In float, so in one map's own coordinates

namespace gmx::world
{
	/// False when embree4.dll can't be loaded. Without it, scenes are empty
	bool RayTracingAvailable();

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
		~RayScene();
		RayScene(RayScene&& other) noexcept;
		RayScene& operator=(RayScene&& other) noexcept;
		RayScene(const RayScene&) = delete;
		RayScene& operator=(const RayScene&) = delete;

		std::size_t Triangles() const { return triangles_; }

		/// Whether anything is hit between origin and origin + direction * maxDistance. direction is a unit vector
		bool Occluded(const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance) const;

		/// The nearest hit, by the index of its triangle as given
		std::optional<RayHit> Closest(const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance) const;

	private:
		RTCSceneTy* scene_ = nullptr;
		std::size_t triangles_ = 0;
	};
}
