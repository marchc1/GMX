#pragma once

#include "gmx/math/vector.h"

#include <cmath>

// IVP's own types as the shipped vphysics.dll lays them out, and the HL <-> IVP conversion

namespace gmx::vphysics
{
	/// IVP_U_Point: metres, IVP axes. hesse is padding here
	struct alignas(16) IvpPoint
	{
		double x = 0.0;
		double y = 0.0;
		double z = 0.0;
		double hesse = 0.0;
	};
	static_assert(sizeof(IvpPoint) == 32);

	struct alignas(16) IvpQuaternion
	{
		double x = 0.0;
		double y = 0.0;
		double z = 0.0;
		double w = 1.0;
	};
	static_assert(sizeof(IvpQuaternion) == 32);

	/// IVP_U_Matrix: three rotation rows, then the origin
	struct alignas(16) IvpMatrix
	{
		IvpPoint rows[3];
		IvpPoint origin;
	};
	static_assert(sizeof(IvpMatrix) == 128);

	/// Exact, unlike the game's float 0.0254 and 39.37. A float read through either path can be one ulp apart
	inline constexpr double MetresPerInch = 0.0254;
	inline constexpr double InchesPerMetre = 1.0 / 0.0254;

	/// IVP (x, y, z) = HL (x, -z, y)
	constexpr IvpPoint ToIvpPosition(const math::Vector3d& hl)
	{
		return {.x = hl.x * MetresPerInch, .y = -hl.z * MetresPerInch, .z = hl.y * MetresPerInch};
	}

	constexpr math::Vector3d ToHlPosition(const IvpPoint& ivp)
	{
		return {ivp.x * InchesPerMetre, ivp.z * InchesPerMetre, -ivp.y * InchesPerMetre};
	}

	/// Metres. The stock world ends inside it (16384 in)
	inline constexpr double FarIvpDistance = 16384.0 * MetresPerInch;

	/// An IVP position (three doubles) out past the stock world
	inline bool IsFarIvp(const double* position)
	{
		return std::abs(position[0]) > FarIvpDistance || std::abs(position[1]) > FarIvpDistance ||
			std::abs(position[2]) > FarIvpDistance;
	}
}
