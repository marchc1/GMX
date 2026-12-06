#include "gmx/level/bounce_probes.h"

#include <algorithm>
#include <cmath>

namespace gmx::level
{
	BounceProbes::BounceProbes(const math::Vector3d& origin, double spacing, const std::array<int, 3>& count)
		: origin_(origin), spacing_(spacing), count_(count)
	{
		auto total = static_cast<std::size_t>(count[0]) * count[1] * count[2];
		cubes_.resize(total);
		present_.assign(total, false);
	}

	math::Vector3d BounceProbes::Point(std::size_t index) const
	{
		auto x = static_cast<int>(index % count_[0]);
		auto y = static_cast<int>(index / count_[0] % count_[1]);
		auto z = static_cast<int>(index / (static_cast<std::size_t>(count_[0]) * count_[1]));
		return origin_ + math::Vector3d{x * spacing_, y * spacing_, z * spacing_};
	}

	void BounceProbes::Set(std::size_t index, const world::LightCube& cube)
	{
		cubes_[index] = cube;
		present_[index] = true;
	}

	void BounceProbes::AddTo(const math::Vector3d& point, world::LightCube& cube) const
	{
		if (cubes_.empty())
			return;
		std::array<int, 3> low{};
		std::array<double, 3> along{};
		for (std::size_t axis = 0; axis < 3; ++axis)
		{
			double at = (point[axis] - origin_[axis]) / spacing_;
			if (at < -1.0 || at > count_[axis])
				return;
			low[axis] = static_cast<int>(std::floor(at));
			along[axis] = at - low[axis];
		}
		std::array<math::Vector3d, 6> sum{};
		double weights = 0.0;
		for (int corner = 0; corner < 8; ++corner)
		{
			std::array<int, 3> at{};
			double weight = 1.0;
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				bool upper = (corner >> axis) & 1;
				at[axis] = low[axis] + (upper ? 1 : 0);
				weight *= upper ? along[axis] : 1.0 - along[axis];
			}
			if (weight <= 0.0 || at[0] < 0 || at[1] < 0 || at[2] < 0 || at[0] >= count_[0] || at[1] >= count_[1] || at[2] >= count_[2])
				continue;
			auto index = (static_cast<std::size_t>(at[2]) * count_[1] + at[1]) * count_[0] + at[0];
			if (!present_[index])
				continue;
			for (std::size_t face = 0; face < 6; ++face)
				sum[face] += math::Vector3d(cubes_[index].faces[face]) * weight;
			weights += weight;
		}
		if (!(weights > 0.0))
			return;
		for (std::size_t face = 0; face < 6; ++face)
			cube.faces[face] = (math::Vector3d(cube.faces[face]) + sum[face] * (1.0 / weights)).ToFloat();
	}
}
