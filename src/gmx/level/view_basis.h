#pragma once

#include "gmx/math/vector.h"

#include <cmath>

// The map seen straight along a direction, as the lighting draws it: depth along the direction, u and v across it

namespace gmx::level
{
	struct ViewBasis
	{
		/// The way the view looks
		math::Vector3d along;
		math::Vector3d u;
		math::Vector3d v;
	};

	inline ViewBasis BasisAlong(const math::Vector3d& direction)
	{
		ViewBasis basis;
		basis.along = math::Normalized(direction);
		math::Vector3d helper = std::abs(basis.along.z) < 0.9 ? math::Vector3d{0.0, 0.0, 1.0} : math::Vector3d{1.0, 0.0, 0.0};
		basis.u = math::Normalized(math::Cross(helper, basis.along));
		basis.v = math::Cross(basis.along, basis.u);
		return basis;
	}
}
