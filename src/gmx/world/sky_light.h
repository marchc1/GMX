#pragma once

#include "gmx/math/vector.h"
#include "gmx/world/keyvalue_text.h"

#include <array>
#include <optional>
#include <span>

// The sun and sky a map's light_environment gives, read the way vrad reads them, so ground GMX lights matches the
// ground vrad lit

namespace gmx::world
{
	struct SkyLight
	{
		/// The way the sun's light travels
		math::Vector3d direction{0.0, 0.0, -1.0};
		/// In vrad's units: a lightmap luxel's linear value times 255
		math::Vector3d sun{};
		math::Vector3d ambient{};
		/// The sine of SunSpreadAngle: how far rays to the sun spread, for its soft shadows
		double sunSpread = 0.0;
	};

	std::optional<SkyLight> SkyLightOf(std::span<const KeyValues> entities, bool hdr);

	/// What vrad bakes into ground that sees all of the sun and sky, as a luxel's linear value
	math::Vector3d OpenGroundLight(const SkyLight& sky, const math::Vector3d& normal);

	/// Linear light from +x, -x, +y, -y, +z and -z over open ground that reflects groundReflectivity: the sky above,
	/// the lit ground below, half of each from the sides. As vrad's leaf ambient, the sun's own light isn't in it
	std::array<math::Vector3d, 6> OpenGroundAmbient(const SkyLight& sky, double groundReflectivity);
}
