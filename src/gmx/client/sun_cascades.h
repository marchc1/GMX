#pragma once

#include "gmx/client/sun_shadows.h"
#include "gmx/math/vector.h"

#include <array>
#include <optional>

// Where the sun's shadow cascades sit. Each is a square across the sun's light around the eye, on a grid a quarter of
// its half wide: it only moves when the eye crosses a step, and what it holds is kept between frames.
// Light space here is in world units: x and y along SunBasis right and up, depth along the way the light goes

namespace gmx::client
{
	inline constexpr int SunCascadeCount = 4;
	/// A cascade's side in texels. The atlas is two by two of them
	inline constexpr int SunCascadeTexels = 2048;
	inline constexpr int SunAtlasTexels = SunCascadeTexels * 2;
	/// Half of each cascade's side
	inline constexpr std::array<double, SunCascadeCount> SunCascadeHalves{768.0, 3072.0, 12288.0, 49152.0};
	/// How far toward the sun past its square a cascade still takes casters
	inline constexpr double SunCasterReach = 32768.0;

	struct SunBasis
	{
		math::Vector3d right;
		math::Vector3d up;
		/// The way the light goes
		math::Vector3d travel;

		static SunBasis Of(const math::Vector3d& travel);
		bool operator==(const SunBasis&) const = default;
	};

	struct SunCascade
	{
		/// The middle of its square
		double x = 0.0;
		double y = 0.0;
		double half = 0.0;
		/// The depths it holds, nearest the sun first
		double nearDepth = 0.0;
		double farDepth = 0.0;

		bool operator==(const SunCascade&) const = default;
	};

	SunCascade CascadeAround(const SunBasis& basis, int index, const math::Vector3d& eye);

	/// Points relative to frame into D3D clip space for drawing a cascade's depth. Row major, for column vectors, as VMatrix
	std::array<float, 16> CascadeClip(const SunBasis& basis, const SunCascade& cascade, const math::Vector3d& frame);

	/// Whether a box in the world reaches into a cascade
	bool CascadeTouches(const SunBasis& basis, const SunCascade& cascade, const math::Vector3d& mins, const math::Vector3d& maxs);

	/// The sun's constants for the world's shaders (client/sun_shadows.h), for points relative to frame. sun is in vrad's
	/// units. Cascades not drawn yet are left out
	void FillSunConstants(float (&constants)[SunRegisters][4], const SunBasis& basis, const std::array<std::optional<SunCascade>, SunCascadeCount>& drawn,
		const math::Vector3d& frame, const math::Vector3d& sun, bool debug = false);
}
