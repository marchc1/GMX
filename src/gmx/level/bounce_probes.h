#pragma once

#include "gmx/math/vector.h"
#include "gmx/world/model_lighting.h"

#include <array>
#include <cstddef>
#include <vector>

// The light bounced between a GMX map's surfaces (level_bounce.h) as models take it: a cube on each point of a grid over
// the meshes, each face the bounced light falling on a surface facing that way. Points inside solid have none, and a
// model blends the cubes of the points around it that have one

namespace gmx::level
{
	class BounceProbes
	{
	public:
		BounceProbes() = default;
		/// count points along x, y and z, spacing apart from origin
		BounceProbes(const math::Vector3d& origin, double spacing, const std::array<int, 3>& count);

		std::size_t Count() const { return cubes_.size(); }
		math::Vector3d Point(std::size_t index) const;
		void Set(std::size_t index, const world::LightCube& cube);

		/// Adds the bounced light at point to cube, blended from the points around it
		void AddTo(const math::Vector3d& point, world::LightCube& cube) const;

	private:
		math::Vector3d origin_;
		double spacing_ = 1.0;
		std::array<int, 3> count_{};
		std::vector<world::LightCube> cubes_;
		std::vector<bool> present_;
	};
}
