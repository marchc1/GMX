#pragma once

#include "gmx/math/vector.h"

namespace gmx::math
{
	/// Same layout as the game's matrix3x4_t
	struct Matrix3x4f
	{
		float m[3][4] = {};
	};
	static_assert(sizeof(Matrix3x4f) == 48);

	/// matrix3x4_t in double. Rows are basis x/y/z components, column 3 is the origin.
	/// Rows are 32 byte aligned so each one is a single AVX register
	struct alignas(32) Matrix3x4d
	{
		double m[3][4] = {};

		static constexpr Matrix3x4d Identity()
		{
			Matrix3x4d identity;
			identity.m[0][0] = identity.m[1][1] = identity.m[2][2] = 1.0;
			return identity;
		}

		static constexpr Matrix3x4d FromFloat(const Matrix3x4f& f)
		{
			Matrix3x4d d;
			for (int row = 0; row < 3; ++row)
				for (int column = 0; column < 4; ++column)
					d.m[row][column] = f.m[row][column];
			return d;
		}

		constexpr Matrix3x4f ToFloat() const
		{
			Matrix3x4f f;
			for (int row = 0; row < 3; ++row)
				for (int column = 0; column < 4; ++column)
					f.m[row][column] = static_cast<float>(m[row][column]);
			return f;
		}

		constexpr Vector3d Column(int column) const
		{
			return {m[0][column], m[1][column], m[2][column]};
		}

		constexpr void SetColumn(int column, const Vector3d& v)
		{
			m[0][column] = v.x;
			m[1][column] = v.y;
			m[2][column] = v.z;
		}

		constexpr Vector3d Origin() const { return Column(3); }
		constexpr void SetOrigin(const Vector3d& origin) { SetColumn(3, origin); }

		constexpr bool operator==(const Matrix3x4d&) const = default;
	};
	static_assert(sizeof(Matrix3x4d) == 96);

	/// VMatrix in double: m[row][column], the translation in column 3
	struct Matrix4x4d
	{
		double m[4][4] = {};

		static constexpr Matrix4x4d Identity()
		{
			Matrix4x4d identity;
			for (int i = 0; i < 4; ++i)
				identity.m[i][i] = 1.0;
			return identity;
		}

		/// With the bottom row 0 0 0 1
		static constexpr Matrix4x4d From3x4(const Matrix3x4d& from)
		{
			Matrix4x4d d;
			for (int row = 0; row < 3; ++row)
				for (int column = 0; column < 4; ++column)
					d.m[row][column] = from.m[row][column];
			d.m[3][3] = 1.0;
			return d;
		}

		constexpr Vector3d Translation() const { return {m[0][3], m[1][3], m[2][3]}; }

		constexpr void SetTranslation(const Vector3d& t)
		{
			m[0][3] = t.x;
			m[1][3] = t.y;
			m[2][3] = t.z;
		}

		constexpr bool operator==(const Matrix4x4d&) const = default;
	};
	static_assert(sizeof(Matrix4x4d) == 128);
}
