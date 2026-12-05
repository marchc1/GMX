#include "gmx/client/sun_cascades.h"

#include <algorithm>
#include <cmath>

namespace gmx::client
{
	SunBasis SunBasis::Of(const math::Vector3d& travel)
	{
		auto along = math::Normalized(travel);
		// straight down has no right of its own
		math::Vector3d side = std::abs(along.z) > 0.999 ? math::Vector3d{1.0, 0.0, 0.0} : math::Vector3d{0.0, 0.0, 1.0};
		auto right = math::Normalized(math::Cross(along, side));
		auto up = math::Cross(right, along);
		return {right, up, along};
	}

	SunCascade CascadeAround(const SunBasis& basis, int index, const math::Vector3d& eye)
	{
		double half = SunCascadeHalves[static_cast<std::size_t>(index)];
		double step = half / 4.0;
		auto snap = [step](double value) { return std::round(value / step) * step; };
		double depth = snap(math::Dot(eye, basis.travel));
		return {snap(math::Dot(eye, basis.right)), snap(math::Dot(eye, basis.up)), half, depth - half * 2.0 - SunCasterReach, depth + half * 2.0};
	}

	std::array<float, 16> CascadeClip(const SunBasis& basis, const SunCascade& cascade, const math::Vector3d& frame)
	{
		double range = cascade.farDepth - cascade.nearDepth;
		auto row = [&](const math::Vector3d& axis, double scale, double from) {
			return std::array<double, 4>{axis.x * scale, axis.y * scale, axis.z * scale, (math::Dot(frame, axis) - from) * scale};
		};
		std::array<std::array<double, 4>, 4> rows{row(basis.right, 1.0 / cascade.half, cascade.x), row(basis.up, 1.0 / cascade.half, cascade.y),
			row(basis.travel, 1.0 / range, cascade.nearDepth), std::array<double, 4>{0.0, 0.0, 0.0, 1.0}};
		std::array<float, 16> clip{};
		for (std::size_t r = 0; r < 4; ++r)
		{
			for (std::size_t c = 0; c < 4; ++c)
				clip[r * 4 + c] = static_cast<float>(rows[r][c]);
		}
		return clip;
	}

	bool CascadeTouches(const SunBasis& basis, const SunCascade& cascade, const math::Vector3d& mins, const math::Vector3d& maxs)
	{
		auto centre = (mins + maxs) * 0.5;
		auto extent = (maxs - mins) * 0.5;
		auto reaches = [&](const math::Vector3d& axis, double low, double high) {
			double middle = math::Dot(centre, axis);
			double radius = std::abs(axis.x) * extent.x + std::abs(axis.y) * extent.y + std::abs(axis.z) * extent.z;
			return middle + radius >= low && middle - radius <= high;
		};
		return reaches(basis.right, cascade.x - cascade.half, cascade.x + cascade.half) &&
			reaches(basis.up, cascade.y - cascade.half, cascade.y + cascade.half) && reaches(basis.travel, cascade.nearDepth, cascade.farDepth);
	}

	void FillSunConstants(float (&constants)[SunRegisters][4], const SunBasis& basis,
		const std::array<std::optional<SunCascade>, SunCascadeCount>& drawn, const math::Vector3d& frame, const math::Vector3d& sun, bool debug)
	{
		auto first = std::ranges::find_if(drawn, [](const auto& cascade) { return cascade.has_value(); });
		SunCascade origin = first != drawn.end() ? **first : SunCascade{};
		auto put = [&](int r, double x, double y, double z, double w) {
			constants[r][0] = static_cast<float>(x);
			constants[r][1] = static_cast<float>(y);
			constants[r][2] = static_cast<float>(z);
			constants[r][3] = static_cast<float>(w);
		};
		put(0, basis.right.x, basis.right.y, basis.right.z, math::Dot(frame, basis.right) - origin.x);
		put(1, basis.up.x, basis.up.y, basis.up.z, math::Dot(frame, basis.up) - origin.y);
		put(2, basis.travel.x, basis.travel.y, basis.travel.z, math::Dot(frame, basis.travel) - origin.nearDepth);
		for (int i = 0; i < SunCascadeCount; ++i)
		{
			const auto& cascade = drawn[static_cast<std::size_t>(i)];
			if (!cascade)
			{
				// nothing is ever inside it
				put(3 + i, 1.0e9, 1.0e9, 1.0, 0.0);
				put(7 + i, 0.0, 0.0, 0.0, 0.0);
				continue;
			}
			put(3 + i, cascade->x - origin.x, cascade->y - origin.y, 0.5 / cascade->half, cascade->half * 2.0 / SunCascadeTexels);
			put(7 + i, cascade->nearDepth - origin.nearDepth, 1.0 / (cascade->farDepth - cascade->nearDepth), 0.0, 0.0);
		}
		put(SunColourRegister, sun.x / 255.0, sun.y / 255.0, sun.z / 255.0, 1.0);
		put(SunTowardRegister, -basis.travel.x, -basis.travel.y, -basis.travel.z, 1.0 / SunAtlasTexels);
		put(13, debug ? 1.0 : 0.0, 0.0, 0.0, 0.0);
	}
}
