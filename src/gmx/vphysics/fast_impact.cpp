#include "gmx/vphysics/fast_impact.h"

#include <algorithm>
#include <limits>

namespace gmx::vphysics
{
	namespace
	{
		double ClosingSpeed(const std::array<ImpactBody, 2>& bodies, const math::Vector3d& normal)
		{
			return -math::Dot(normal, bodies[1].linear - bodies[0].linear);
		}

		double SmallestMovableRadius(const std::array<ImpactBody, 2>& bodies)
		{
			double radius = std::numeric_limits<double>::infinity();
			for (const auto& body : bodies)
			{
				if (body.movable)
					radius = std::min(radius, body.radius);
			}
			return radius;
		}

		double InverseMass(const ImpactBody& body)
		{
			return body.movable ? body.inverseMass : 0.0;
		}
	}

	std::optional<std::array<ImpactVelocities, 2>> CorrectFastApproach(const std::array<ImpactBody, 2>& before,
		const std::array<ImpactBody, 2>& after, const math::Vector3d& normal, double restitution, double psiSeconds)
	{
		double closingBefore = ClosingSpeed(before, normal);
		if (closingBefore <= MinimumClosingSpeed)
			return std::nullopt;

		double closingAfter = ClosingSpeed(after, normal);
		double radius = SmallestMovableRadius(after);
		if (closingAfter * psiSeconds <= FastApproachRadii * radius)
			return std::nullopt;

		double inverseMasses = InverseMass(after[0]) + InverseMass(after[1]);
		if (inverseMasses <= 0.0)
			return std::nullopt;

		// separate the centres at IVP's own restitution, as the slow impact sequence would have
		double change = closingAfter + restitution * std::max(closingBefore, closingAfter);
		double impulse = change / inverseMasses;

		std::array<ImpactVelocities, 2> corrected;
		corrected[0] = {after[0].linear - normal * (impulse * InverseMass(after[0])), before[0].angular};
		corrected[1] = {after[1].linear + normal * (impulse * InverseMass(after[1])), before[1].angular};

		for (int side = 0; side < 2; ++side)
		{
			if (!after[side].movable)
				corrected[side] = {after[side].linear, after[side].angular};
		}

		return corrected;
	}
}
