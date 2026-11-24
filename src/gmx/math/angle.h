#pragma once

namespace gmx::math
{
	/// Same layout as the game's QAngle. Degrees. Angles stay float, only positions go double
	struct Angle
	{
		float pitch = 0.0f;
		float yaw = 0.0f;
		float roll = 0.0f;

		constexpr bool operator==(const Angle&) const = default;
	};
	static_assert(sizeof(Angle) == 12);

	inline constexpr double Pi = 3.14159265358979323846;

	constexpr double DegToRad(double degrees)
	{
		return degrees * (Pi / 180.0);
	}

	constexpr double RadToDeg(double radians)
	{
		return radians * (180.0 / Pi);
	}
}
