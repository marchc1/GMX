#pragma once

#include <cmath>
#include <cstddef>

namespace gmx::math
{
	/// Same layout as the game's Vector
	struct Vector3f
	{
		float x = 0.0f;
		float y = 0.0f;
		float z = 0.0f;

		constexpr bool operator==(const Vector3f&) const = default;
	};
	static_assert(sizeof(Vector3f) == 12);

	struct Vector3d
	{
		double x = 0.0;
		double y = 0.0;
		double z = 0.0;

		constexpr Vector3d() = default;
		constexpr Vector3d(double x, double y, double z) : x(x), y(y), z(z) {}
		constexpr explicit Vector3d(const Vector3f& v) : x(v.x), y(v.y), z(v.z) {}

		constexpr Vector3f ToFloat() const
		{
			return {static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)};
		}

		constexpr double& operator[](std::size_t i) { return this->*Components[i]; }
		constexpr double operator[](std::size_t i) const { return this->*Components[i]; }

		constexpr Vector3d operator-() const { return {-x, -y, -z}; }
		constexpr Vector3d operator+(const Vector3d& o) const { return {x + o.x, y + o.y, z + o.z}; }
		constexpr Vector3d operator-(const Vector3d& o) const { return {x - o.x, y - o.y, z - o.z}; }
		constexpr Vector3d operator*(double s) const { return {x * s, y * s, z * s}; }
		constexpr Vector3d operator/(double s) const { return {x / s, y / s, z / s}; }

		constexpr Vector3d& operator+=(const Vector3d& o) { return *this = *this + o; }
		constexpr Vector3d& operator-=(const Vector3d& o) { return *this = *this - o; }
		constexpr Vector3d& operator*=(double s) { return *this = *this * s; }
		constexpr Vector3d& operator/=(double s) { return *this = *this / s; }

		constexpr bool operator==(const Vector3d&) const = default;

	private:
		static constexpr double Vector3d::*Components[] = {&Vector3d::x, &Vector3d::y, &Vector3d::z};
	};

	constexpr Vector3d operator*(double s, const Vector3d& v)
	{
		return v * s;
	}

	constexpr double Dot(const Vector3d& a, const Vector3d& b)
	{
		return a.x * b.x + a.y * b.y + a.z * b.z;
	}

	constexpr Vector3d Cross(const Vector3d& a, const Vector3d& b)
	{
		return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
	}

	constexpr double LengthSqr(const Vector3d& v)
	{
		return Dot(v, v);
	}

	inline double Length(const Vector3d& v)
	{
		return std::sqrt(LengthSqr(v));
	}

	inline double Distance(const Vector3d& a, const Vector3d& b)
	{
		return Length(b - a);
	}

	constexpr Vector3d Lerp(const Vector3d& a, const Vector3d& b, double t)
	{
		return a + (b - a) * t;
	}

	/// VectorNormalize: normalizes in place and returns the old length. A zero vector stays zero
	inline double Normalize(Vector3d& v)
	{
		double length = Length(v);
		if (length != 0.0)
			v /= length;
		return length;
	}

	inline Vector3d Normalized(Vector3d v)
	{
		Normalize(v);
		return v;
	}
}
