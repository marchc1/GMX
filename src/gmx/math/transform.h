#pragma once

#include "gmx/math/angle.h"
#include "gmx/math/matrix.h"
#include "gmx/math/vector.h"

// Double versions of the SDK's mathlib_base.cpp functions, under the same names and conventions

namespace gmx::math
{
	struct Basis
	{
		Vector3d forward;
		Vector3d right;
		Vector3d up;
	};

	Vector3d AngleVectors(const Angle& angles);
	Basis AngleBasis(const Angle& angles);

	/// Forward vector to angles. Pitch and yaw come back in [0, 360), roll is 0
	Angle VectorAngles(const Vector3d& forward);

	Matrix3x4d AngleMatrix(const Angle& angles, const Vector3d& origin = {});

	/// Ignores the origin. Gimbal lock (forward within 0.001 of vertical) gives roll 0, like the SDK
	Angle MatrixAngles(const Matrix3x4d& matrix);

	/// in1 * in2: transforms by in2 first, then in1
	Matrix3x4d ConcatTransforms(const Matrix3x4d& in1, const Matrix3x4d& in2);

	/// MatrixInvert. Only valid for orthonormal rotations, like the SDK's
	Matrix3x4d MatrixInvert(const Matrix3x4d& matrix);

	constexpr Vector3d VectorRotate(const Vector3d& v, const Matrix3x4d& m)
	{
		return {
			v.x * m.m[0][0] + v.y * m.m[0][1] + v.z * m.m[0][2],
			v.x * m.m[1][0] + v.y * m.m[1][1] + v.z * m.m[1][2],
			v.x * m.m[2][0] + v.y * m.m[2][1] + v.z * m.m[2][2],
		};
	}

	constexpr Vector3d VectorIRotate(const Vector3d& v, const Matrix3x4d& m)
	{
		return {
			v.x * m.m[0][0] + v.y * m.m[1][0] + v.z * m.m[2][0],
			v.x * m.m[0][1] + v.y * m.m[1][1] + v.z * m.m[2][1],
			v.x * m.m[0][2] + v.y * m.m[1][2] + v.z * m.m[2][2],
		};
	}

	constexpr Vector3d VectorTransform(const Vector3d& v, const Matrix3x4d& m)
	{
		return VectorRotate(v, m) + m.Origin();
	}

	constexpr Vector3d VectorITransform(const Vector3d& v, const Matrix3x4d& m)
	{
		return VectorIRotate(v - m.Origin(), m);
	}
}
