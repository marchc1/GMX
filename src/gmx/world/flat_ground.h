#pragma once

#include "gmx/world/ground.h"

#include <string>

namespace gmx::world
{
	/// Solid below one height, everywhere
	class FlatGround final : public Ground
	{
	public:
		explicit FlatGround(GroundSurface surface) : surface_(std::move(surface)) {}

		GroundHit Trace(const math::Vector3d& start, const math::Vector3d& delta, const math::Vector3d& extents) const override;
		bool Solid(const math::Vector3d& point) const override;
		std::optional<GroundSurface> SurfaceIn(const math::Vector3d& lo, const math::Vector3d& hi) const override;

	private:
		GroundSurface surface_;
	};
}
