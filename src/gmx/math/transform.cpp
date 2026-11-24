#include "gmx/math/transform.h"

#include <cmath>

#if defined(__AVX2__)
#include <immintrin.h>
#endif

namespace gmx::math
{
	namespace
	{
		struct SinCos
		{
			double sin;
			double cos;
		};

		SinCos SinCosDegrees(float degrees)
		{
			double radians = DegToRad(degrees);
			return {std::sin(radians), std::cos(radians)};
		}

		float Degrees(double radians)
		{
			return static_cast<float>(RadToDeg(radians));
		}
	}

	Vector3d AngleVectors(const Angle& angles)
	{
		auto [sp, cp] = SinCosDegrees(angles.pitch);
		auto [sy, cy] = SinCosDegrees(angles.yaw);
		return {cp * cy, cp * sy, -sp};
	}

	Basis AngleBasis(const Angle& angles)
	{
		auto [sp, cp] = SinCosDegrees(angles.pitch);
		auto [sy, cy] = SinCosDegrees(angles.yaw);
		auto [sr, cr] = SinCosDegrees(angles.roll);

		return {
			.forward = {cp * cy, cp * sy, -sp},
			.right = {-sr * sp * cy + cr * sy, -sr * sp * sy - cr * cy, -sr * cp},
			.up = {cr * sp * cy + sr * sy, cr * sp * sy - sr * cy, cr * cp},
		};
	}

	Angle VectorAngles(const Vector3d& forward)
	{
		if (forward.x == 0.0 && forward.y == 0.0)
			return {.pitch = forward.z > 0.0 ? 270.0f : 90.0f, .yaw = 0.0f, .roll = 0.0f};

		double yaw = RadToDeg(std::atan2(forward.y, forward.x));
		if (yaw < 0.0)
			yaw += 360.0;

		double pitch = RadToDeg(std::atan2(-forward.z, std::hypot(forward.x, forward.y)));
		if (pitch < 0.0)
			pitch += 360.0;

		return {.pitch = static_cast<float>(pitch), .yaw = static_cast<float>(yaw), .roll = 0.0f};
	}

	Matrix3x4d AngleMatrix(const Angle& angles, const Vector3d& origin)
	{
		auto [sp, cp] = SinCosDegrees(angles.pitch);
		auto [sy, cy] = SinCosDegrees(angles.yaw);
		auto [sr, cr] = SinCosDegrees(angles.roll);

		// (yaw * pitch) * roll
		Matrix3x4d m;
		m.m[0][0] = cp * cy;
		m.m[1][0] = cp * sy;
		m.m[2][0] = -sp;

		m.m[0][1] = sp * sr * cy - cr * sy;
		m.m[1][1] = sp * sr * sy + cr * cy;
		m.m[2][1] = sr * cp;

		m.m[0][2] = sp * cr * cy + sr * sy;
		m.m[1][2] = sp * cr * sy - sr * cy;
		m.m[2][2] = cr * cp;

		m.SetOrigin(origin);
		return m;
	}

	Angle MatrixAngles(const Matrix3x4d& matrix)
	{
		Vector3d forward = matrix.Column(0);
		Vector3d left = matrix.Column(1);
		double upZ = matrix.m[2][2];

		double xyDist = std::hypot(forward.x, forward.y);
		float pitch = Degrees(std::atan2(-forward.z, xyDist));

		if (xyDist > 0.001)
			return {.pitch = pitch, .yaw = Degrees(std::atan2(forward.y, forward.x)), .roll = Degrees(std::atan2(left.z, upZ))};

		// forward is mostly z, so use left for yaw
		return {.pitch = pitch, .yaw = Degrees(std::atan2(-left.x, left.y)), .roll = 0.0f};
	}

	Matrix3x4d ConcatTransforms(const Matrix3x4d& in1, const Matrix3x4d& in2)
	{
		Matrix3x4d out;

#if defined(__AVX2__)
		const __m256d b0 = _mm256_load_pd(in2.m[0]);
		const __m256d b1 = _mm256_load_pd(in2.m[1]);
		const __m256d b2 = _mm256_load_pd(in2.m[2]);
		const __m256d originLane = _mm256_set_pd(1.0, 0.0, 0.0, 0.0);

		for (int row = 0; row < 3; ++row)
		{
			const double* a = in1.m[row];
			__m256d r = _mm256_mul_pd(_mm256_set1_pd(a[0]), b0);
			r = _mm256_add_pd(r, _mm256_mul_pd(_mm256_set1_pd(a[1]), b1));
			r = _mm256_add_pd(r, _mm256_mul_pd(_mm256_set1_pd(a[2]), b2));
			r = _mm256_add_pd(r, _mm256_mul_pd(_mm256_set1_pd(a[3]), originLane));
			_mm256_store_pd(out.m[row], r);
		}
#else
		for (int row = 0; row < 3; ++row)
		{
			const double* a = in1.m[row];
			for (int column = 0; column < 4; ++column)
				out.m[row][column] = a[0] * in2.m[0][column] + a[1] * in2.m[1][column] + a[2] * in2.m[2][column];
			out.m[row][3] += a[3];
		}
#endif

		return out;
	}

	Matrix3x4d MatrixInvert(const Matrix3x4d& matrix)
	{
		Matrix3x4d out;
		for (int row = 0; row < 3; ++row)
			for (int column = 0; column < 3; ++column)
				out.m[row][column] = matrix.m[column][row];

		Vector3d origin = matrix.Origin();
		for (int row = 0; row < 3; ++row)
			out.m[row][3] = -(origin.x * out.m[row][0] + origin.y * out.m[row][1] + origin.z * out.m[row][2]);

		return out;
	}
}
