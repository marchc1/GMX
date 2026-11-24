#pragma once

#include "gmx/math/vector.h"

#include <bit>
#include <cstdint>

// A double owns the value. The float next to it is what unconverted game code still reads and writes.
// If the float no longer matches the double, something unconverted wrote it, and the double adopts that

namespace gmx::mirror
{
	/// Bit for bit, so NaN matches NaN and -0 doesn't match 0
	constexpr bool SameBits(float a, float b)
	{
		return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b);
	}

	constexpr bool SameBits(const math::Vector3f& a, const math::Vector3f& b)
	{
		return SameBits(a.x, b.x) && SameBits(a.y, b.y) && SameBits(a.z, b.z);
	}

	constexpr float Narrow(double value)
	{
		return static_cast<float>(value);
	}

	constexpr math::Vector3f Narrow(const math::Vector3d& value)
	{
		return value.ToFloat();
	}

	constexpr double Widen(float value)
	{
		return value;
	}

	constexpr math::Vector3d Widen(const math::Vector3f& value)
	{
		return math::Vector3d(value);
	}

	template <class Double, class Float>
	constexpr bool Diverged(const Double& value, const Float& mirror)
	{
		return !SameBits(Narrow(value), mirror);
	}

	enum class Resolution
	{
		Kept,
		Adopted,
	};

	template <class Double, class Float>
	constexpr Resolution Resolve(Double& value, const Float& mirror)
	{
		if (!Diverged(value, mirror))
			return Resolution::Kept;

		value = Widen(mirror);
		return Resolution::Adopted;
	}

	template <class Double, class Float>
	constexpr void Store(Double& value, Float& mirror, const Double& next)
	{
		value = next;
		mirror = Narrow(next);
	}
}
