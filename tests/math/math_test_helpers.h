#pragma once

#include "gmx/math/angle.h"
#include "gmx/math/matrix.h"
#include "gmx/math/vector.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <random>

namespace math_test
{
	using namespace gmx::math;

	class Random
	{
	public:
		explicit Random(unsigned seed = 1234) : engine_(seed) {}

		double Uniform(double low, double high)
		{
			return std::uniform_real_distribution<double>(low, high)(engine_);
		}

		float UniformFloat(float low, float high)
		{
			return static_cast<float>(Uniform(low, high));
		}

		/// Stays clear of gimbal lock
		Angle NormalAngle()
		{
			return {UniformFloat(-85.0f, 85.0f), UniformFloat(-180.0f, 180.0f), UniformFloat(-180.0f, 180.0f)};
		}

		Vector3f Vector(float magnitude)
		{
			return {UniformFloat(-magnitude, magnitude), UniformFloat(-magnitude, magnitude), UniformFloat(-magnitude, magnitude)};
		}

	private:
		std::mt19937 engine_;
	};

	/// Float-sized error allowance. operandScale covers results that cancel out of larger operands,
	/// where float error follows the operands rather than the result
	inline double FloatTolerance(double value, double operandScale = 1.0)
	{
		return std::max(2e-5 * std::max(1.0, std::abs(value)), 1e-6 * operandScale);
	}

	inline double AngleDifference(double a, double b)
	{
		double d = std::fmod(a - b, 360.0);
		if (d > 180.0)
			d -= 360.0;
		if (d < -180.0)
			d += 360.0;
		return std::abs(d);
	}

	inline void ExpectNearFloat(const Vector3d& actual, const Vector3f& reference, double operandScale = 1.0)
	{
		EXPECT_NEAR(actual.x, reference.x, FloatTolerance(reference.x, operandScale));
		EXPECT_NEAR(actual.y, reference.y, FloatTolerance(reference.y, operandScale));
		EXPECT_NEAR(actual.z, reference.z, FloatTolerance(reference.z, operandScale));
	}

	/// originScale only applies to the origin column, rotations are always held to float precision
	inline void ExpectNearFloat(const Matrix3x4d& actual, const Matrix3x4f& reference, double originScale = 1.0)
	{
		for (int row = 0; row < 3; ++row)
			for (int column = 0; column < 4; ++column)
				EXPECT_NEAR(actual.m[row][column], reference.m[row][column],
					FloatTolerance(reference.m[row][column], column == 3 ? originScale : 1.0))
					<< "row " << row << " column " << column;
	}

	inline void ExpectSameAngle(const Angle& actual, const Angle& reference, double degrees = 1e-3)
	{
		EXPECT_LE(AngleDifference(actual.pitch, reference.pitch), degrees) << actual.pitch << " vs " << reference.pitch;
		EXPECT_LE(AngleDifference(actual.yaw, reference.yaw), degrees) << actual.yaw << " vs " << reference.yaw;
		EXPECT_LE(AngleDifference(actual.roll, reference.roll), degrees) << actual.roll << " vs " << reference.roll;
	}

	inline void ExpectNear(const Vector3d& actual, const Vector3d& expected, double tolerance)
	{
		EXPECT_NEAR(actual.x, expected.x, tolerance);
		EXPECT_NEAR(actual.y, expected.y, tolerance);
		EXPECT_NEAR(actual.z, expected.z, tolerance);
	}
}
