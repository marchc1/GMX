#pragma once

#include "gmx/math/vector.h"

#include <array>
#include <optional>

// IVP solves a face-on impact at one corner. That mostly spins both bodies while their centres keep closing,
// and IVP counts on follow-up impacts at the other corners. At speed the bodies are through each other first.
// This finishes the impact through the centres right after IVP's solve

namespace gmx::vphysics
{
	/// One side of an impact, in IVP units (m, m/s, rad/s)
	struct ImpactBody
	{
		math::Vector3d linear;
		math::Vector3d angular;
		double inverseMass = 0.0;
		/// IVP_Core::upper_limit_radius
		double radius = 0.0;
		bool movable = true;
	};

	struct ImpactVelocities
	{
		math::Vector3d linear;
		math::Vector3d angular;
	};

	/// How far the centres may still close in one PSI after IVP's solve, in radii of the smaller movable body.
	/// Measured: small props head-on at the stock 4000 in/s limit reach about 3.7 and IVP copes; 64 in boxes at
	/// 20000 in/s reach 5.3 and still bounce; a 32 in box into a static slab at 20000 in/s reaches 7.4 and goes through
	inline constexpr double FastApproachRadii = 5.0;

	/// m/s. Two bodies head-on at the stock 4000 in/s server limit. Nothing below this changes.
	/// Stock IVP lets small props through each other below it too. Left alone, it's how vanilla plays
	inline constexpr double MinimumClosingSpeed = 2.0 * 4000.0 * 0.0254;

	/// normal points from body 0 to body 1's side, like IVP's contact normal (approaching when n.(v1 - v0) < 0).
	/// restitution is IVP's speed ratio for this impact. Returns the corrected velocities, or nothing when IVP's
	/// result can stand
	std::optional<std::array<ImpactVelocities, 2>> CorrectFastApproach(const std::array<ImpactBody, 2>& before,
		const std::array<ImpactBody, 2>& after, const math::Vector3d& normal, double restitution, double psiSeconds);
}
