#include "gmx/world/flat_ground.h"

#include "gmx/world/keyvalue_text.h"

#include <algorithm>

namespace gmx::world
{
	namespace
	{
		/// DIST_EPSILON: how far short of a brush the engine stops a trace
		constexpr double StopShort = 0.03125;
	}

	std::optional<TextureAxis> TextureAxis::Parse(std::string_view text)
	{
		auto numbers = NumbersIn(text);
		if (numbers.size() != 5 || numbers[4] == 0.0)
			return std::nullopt;
		return TextureAxis{{numbers[0], numbers[1], numbers[2]}, numbers[3], numbers[4]};
	}

	// The engine's box against one brush plane (CM_ClipBoxToBrush), for the plane z = height with solid below
	GroundHit FlatGround::Trace(const math::Vector3d& start, const math::Vector3d& delta, const math::Vector3d& extents) const
	{
		GroundHit hit;
		hit.distance = surface_.height;
		double d1 = start.z - extents.z - surface_.height;
		double d2 = start.z + delta.z - extents.z - surface_.height;
		if (d1 < 0.0)
		{
			hit.startSolid = true;
			if (d2 < 0.0)
			{
				hit.allSolid = true;
				hit.fraction = 0.0;
			}
			return hit;
		}
		if (d2 >= StopShort || d2 >= d1)
			return hit;
		hit.fraction = std::max(0.0, (d1 - StopShort) / (d1 - d2));
		return hit;
	}

	bool FlatGround::Solid(const math::Vector3d& point) const
	{
		return point.z < surface_.height;
	}

	std::optional<GroundSurface> FlatGround::SurfaceIn(const math::Vector3d& lo, const math::Vector3d& hi) const
	{
		if (surface_.height < lo.z || surface_.height > hi.z)
			return std::nullopt;
		return surface_;
	}
}
