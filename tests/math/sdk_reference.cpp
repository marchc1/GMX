#include "sdk_reference.h"

#include <cstring>

#include "mathlib/mathlib.h"
#include "mathlib/vector.h"

namespace sdk
{
	namespace
	{
		struct Init
		{
			Init() { MathLib_Init(2.2f, 2.2f, 0.0f, 2, false, true, true, false); }
		};

		void EnsureInit()
		{
			static Init init;
		}

		::Vector In(const Vector3f& v)
		{
			return ::Vector(v.x, v.y, v.z);
		}

		Vector3f Out(const ::Vector& v)
		{
			return {v.x, v.y, v.z};
		}

		::QAngle In(const Angle& a)
		{
			return ::QAngle(a.pitch, a.yaw, a.roll);
		}

		Angle Out(const ::QAngle& a)
		{
			return {a.x, a.y, a.z};
		}

		matrix3x4_t In(const Matrix3x4f& m)
		{
			matrix3x4_t out;
			std::memcpy(out.Base(), m.m, sizeof(m.m));
			return out;
		}

		Matrix3x4f Out(const matrix3x4_t& m)
		{
			Matrix3x4f out;
			std::memcpy(out.m, m.Base(), sizeof(out.m));
			return out;
		}
	}

	Basis AngleVectors(const Angle& angles)
	{
		EnsureInit();
		::Vector forward, right, up;
		::AngleVectors(In(angles), &forward, &right, &up);
		return {Out(forward), Out(right), Out(up)};
	}

	Angle VectorAngles(const Vector3f& forward)
	{
		EnsureInit();
		::QAngle angles;
		::VectorAngles(In(forward), angles);
		return Out(angles);
	}

	Matrix3x4f AngleMatrix(const Angle& angles, const Vector3f& origin)
	{
		EnsureInit();
		matrix3x4_t m;
		::AngleMatrix(In(angles), In(origin), m);
		return Out(m);
	}

	Angle MatrixAngles(const Matrix3x4f& matrix)
	{
		EnsureInit();
		::QAngle angles;
		::MatrixAngles(In(matrix), angles);
		return Out(angles);
	}

	Matrix3x4f ConcatTransforms(const Matrix3x4f& in1, const Matrix3x4f& in2)
	{
		EnsureInit();
		matrix3x4_t out;
		::ConcatTransforms(In(in1), In(in2), out);
		return Out(out);
	}

	Matrix3x4f MatrixInvert(const Matrix3x4f& matrix)
	{
		EnsureInit();
		matrix3x4_t out;
		::MatrixInvert(In(matrix), out);
		return Out(out);
	}

	Vector3f VectorTransform(const Vector3f& v, const Matrix3x4f& m)
	{
		EnsureInit();
		::Vector out;
		::VectorTransform(In(v), In(m), out);
		return Out(out);
	}

	Vector3f VectorITransform(const Vector3f& v, const Matrix3x4f& m)
	{
		EnsureInit();
		::Vector out;
		::VectorITransform(In(v), In(m), out);
		return Out(out);
	}

	Vector3f VectorRotate(const Vector3f& v, const Matrix3x4f& m)
	{
		EnsureInit();
		::Vector out;
		::VectorRotate(In(v), In(m), out);
		return Out(out);
	}

	Vector3f VectorIRotate(const Vector3f& v, const Matrix3x4f& m)
	{
		EnsureInit();
		::Vector out;
		::VectorIRotate(In(v), In(m), out);
		return Out(out);
	}

	float VectorNormalize(Vector3f& v)
	{
		EnsureInit();
		::Vector sdkVector = In(v);
		float length = ::VectorNormalize(sdkVector);
		v = Out(sdkVector);
		return length;
	}

	bool SolveInverseQuadraticMonotonic(float x1, float y1, float x2, float y2, float x3, float y3, float& a, float& b, float& c)
	{
		EnsureInit();
		return ::SolveInverseQuadraticMonotonic(x1, y1, x2, y2, x3, y3, a, b, c);
	}
}
