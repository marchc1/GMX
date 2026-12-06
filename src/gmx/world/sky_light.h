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
		/// Whether the sun's light bounces. vrad bounces only light without a light style, and vbsp gives one to a
		/// light_environment with a name. The sky's light always bounces
		bool sunBounces = true;
	};

	std::optional<SkyLight> SkyLightOf(std::span<const KeyValues> entities, bool hdr);

	/// A light's colour key as vrad's LightForKey reads it: "r g b [brightness]", or LDR then HDR, to linear in vrad's
	/// units. Nullopt without the key, or with a negative value (an HDR key left at -1)
	std::optional<math::Vector3d> LightKey(const KeyValues& e, std::string_view key, bool hdr);

	/// The way a light points as SetupLightNormalFromProps works it out from angles, angle and pitch
	math::Vector3d LightDirectionOf(const KeyValues& e);

	/// A light_environment's keys as Hammer shows them: the way it points (pitch below the horizon is negative), its
	/// colours 0 to 255 and brightnesses. LDR ones: an HDR light falls back to them
	struct SkyKeys
	{
		double pitch = -90.0;
		double yaw = 0.0;
		math::Vector3d sunColor{255.0, 255.0, 255.0};
		double sunBrightness = 200.0;
		math::Vector3d ambientColor{255.0, 255.0, 255.0};
		double ambientBrightness = 20.0;
		double spreadDegrees = 0.0;

		bool operator==(const SkyKeys&) const = default;
	};

	/// The first light_environment's, nullopt without one
	std::optional<SkyKeys> SkyKeysOf(std::span<const KeyValues> entities);

	/// The light keys give, HDR or not alike
	SkyLight SkyLightOf(const SkyKeys& keys);

	/// What vrad bakes into ground that sees all of the sun and sky, as a luxel's linear value
	math::Vector3d OpenGroundLight(const SkyLight& sky, const math::Vector3d& normal);

	/// Linear light from +x, -x, +y, -y, +z and -z over open ground that reflects groundReflectivity: the sky above,
	/// the lit ground below, half of each from the sides. As vrad's leaf ambient, the sun's own light isn't in it
	std::array<math::Vector3d, 6> OpenGroundAmbient(const SkyLight& sky, double groundReflectivity);
}
