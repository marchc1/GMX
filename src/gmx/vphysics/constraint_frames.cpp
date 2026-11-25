#include "gmx/vphysics/constraint_frames.h"

#include "gmx/math/transform.h"

#include <algorithm>
#include <cmath>

namespace gmx::vphysics
{
	namespace
	{
		double FloatStep(double magnitude)
		{
			auto f = static_cast<float>(std::abs(magnitude));
			return static_cast<double>(std::nextafter(f, INFINITY)) - f;
		}

		constexpr double MetresPerInch = 0.0254;
		/// a few roundings on the way: both objects, both conversions
		constexpr double Steps = 8.0;
		constexpr double RotationSlack = 1e-3;
	}

	bool IsFar(const math::Vector3d& position)
	{
		return std::abs(position.x) >= FarFromOrigin || std::abs(position.y) >= FarFromOrigin ||
			std::abs(position.z) >= FarFromOrigin;
	}

	double FloatSlack(double distance)
	{
		double inches = FloatStep(distance);
		double metres = FloatStep(distance * MetresPerInch) / MetresPerInch;
		return Steps * (inches + metres) + 0.01;
	}

	math::Matrix3x4d Relative(const math::Matrix3x4d& reference, const math::Matrix3x4d& attached)
	{
		return math::ConcatTransforms(math::MatrixInvert(reference), attached);
	}

	math::Vector3d SnapToAxis(math::Vector3d direction)
	{
		// 0.002 like the SDK's, in cosine
		constexpr double Epsilon = 0.002;
		for (std::size_t i = 0; i < 3; ++i)
		{
			if (std::abs(direction[i]) > 1.0 - Epsilon)
			{
				double sign = direction[i] < 0.0 ? -1.0 : 1.0;
				direction = {};
				direction[i] = sign;
				break;
			}
		}
		return direction;
	}

	math::Vector3d UnitDirection(const math::Vector3d& v)
	{
		double length = std::sqrt(math::Dot(v, v));
		return length > 0.0 ? v / length : v;
	}

	bool CloseEnough(const math::Matrix3x4f& game, const math::Matrix3x4d& ours, double distance)
	{
		double slack = FloatSlack(distance);
		for (int row = 0; row < 3; ++row)
		{
			for (int column = 0; column < 3; ++column)
			{
				if (std::abs(game.m[row][column] - ours.m[row][column]) > RotationSlack)
					return false;
			}
			if (std::abs(game.m[row][3] - ours.m[row][3]) > slack)
				return false;
		}
		return true;
	}

	bool CloseEnough(const math::Vector3f& game, const math::Vector3d& ours, double distance)
	{
		double slack = FloatSlack(distance);
		return std::abs(game.x - ours.x) <= slack && std::abs(game.y - ours.y) <= slack && std::abs(game.z - ours.z) <= slack;
	}

	SlideLimits SlideEnds(const math::Vector3d& axis, const math::Vector3d& start, const math::Vector3d& end,
		const math::Vector3d& attached)
	{
		SlideLimits limits{math::Dot(axis, start), math::Dot(axis, end)};
		if (limits.max < limits.min)
			std::swap(limits.min, limits.max);

		// widened so the attached object's starting place is inside, which then becomes 0
		double here = math::Dot(attached, axis);
		limits.min = std::min(limits.min, here) - here;
		limits.max = std::max(limits.max, here) - here;
		return limits;
	}
}
