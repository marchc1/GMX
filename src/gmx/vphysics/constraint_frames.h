#pragma once

#include "gmx/math/matrix.h"
#include "gmx/math/vector.h"

#include <array>
#include <optional>

// Constraint attachment frames in double. The game works them out from float world positions: the constraint
// entity's origin, its keyvalues, the objects' float matrices, and vphysics then goes through float metres.
// Far out that's hundreds of units off. Each fix recomputes a value the way the game meant it, from doubles,
// and only takes over when the game's value is that value give or take float. In the stock world nothing changes

namespace gmx::vphysics
{
	/// What the constraint entity being activated was made from
	struct ConstraintSource
	{
		/// Its EntityToWorldTransform with the double origin
		math::Matrix3x4d frame;
		/// Vector keyvalues set from Lua, in double
		std::optional<math::Vector3d> attachPoint;
		std::optional<math::Vector3d> hingeAxis;
		std::optional<math::Vector3d> slideAxis;
		std::optional<math::Vector3d> springAxis;
		/// The rope's explicit "length", which wins over the measured one when positive
		std::optional<double> length;
		/// A pulley's second pulley point, the length it adds, and its gear ratio
		std::optional<math::Vector3d> position2;
		std::optional<double> addLength;
		std::optional<double> gearRatio;

		math::Vector3d Origin() const { return frame.Origin(); }
	};

	/// Units from the origin where the game's float math starts to matter. The stock world ends here
	inline constexpr double FarFromOrigin = 16384.0;

	bool IsFar(const math::Vector3d& position);

	/// How far the game's float position math can be off at this distance, through float inches and float metres
	double FloatSlack(double distance);

	/// reference^-1 * attached: the attached frame in reference space
	math::Matrix3x4d Relative(const math::Matrix3x4d& reference, const math::Matrix3x4d& attached);

	/// UTIL_SnapDirectionToAxis
	math::Vector3d SnapToAxis(math::Vector3d direction);

	math::Vector3d UnitDirection(const math::Vector3d& v);

	/// Whether two attachment matrices agree to the float slack of where they were computed
	bool CloseEnough(const math::Matrix3x4f& game, const math::Matrix3x4d& ours, double distance);
	bool CloseEnough(const math::Vector3f& game, const math::Vector3d& ours, double distance);

	struct SlideLimits
	{
		double min = 0.0;
		double max = 0.0;
	};

	/// CPhysSlideConstraint's ends along the axis, with the attached object's position as 0
	SlideLimits SlideEnds(const math::Vector3d& axis, const math::Vector3d& start, const math::Vector3d& end,
		const math::Vector3d& attached);
}
