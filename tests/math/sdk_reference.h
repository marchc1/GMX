#pragma once

#include "gmx/math/angle.h"
#include "gmx/math/matrix.h"
#include "gmx/math/vector.h"

// The SDK's float mathlib, called through GMX's float layouts. Only sdk_reference.cpp sees SDK headers

namespace sdk
{
	using gmx::math::Angle;
	using gmx::math::Matrix3x4f;
	using gmx::math::Vector3f;

	struct Basis
	{
		Vector3f forward;
		Vector3f right;
		Vector3f up;
	};

	Basis AngleVectors(const Angle& angles);
	Angle VectorAngles(const Vector3f& forward);
	Matrix3x4f AngleMatrix(const Angle& angles, const Vector3f& origin);
	Angle MatrixAngles(const Matrix3x4f& matrix);
	Matrix3x4f ConcatTransforms(const Matrix3x4f& in1, const Matrix3x4f& in2);
	Matrix3x4f MatrixInvert(const Matrix3x4f& matrix);
	Vector3f VectorTransform(const Vector3f& v, const Matrix3x4f& m);
	Vector3f VectorITransform(const Vector3f& v, const Matrix3x4f& m);
	Vector3f VectorRotate(const Vector3f& v, const Matrix3x4f& m);
	Vector3f VectorIRotate(const Vector3f& v, const Matrix3x4f& m);
	float VectorNormalize(Vector3f& v);
	bool SolveInverseQuadraticMonotonic(float x1, float y1, float x2, float y2, float x3, float y3, float& a, float& b, float& c);
}
