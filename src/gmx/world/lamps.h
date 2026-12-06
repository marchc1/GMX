#pragma once

#include "gmx/math/vector.h"
#include "gmx/world/keyvalue_text.h"
#include "gmx/world/model_lighting.h"

#include <span>
#include <vector>

// A map's light and light_spot entities as vrad bakes them (ParseLightPoint, ParseLightSpot, ParseLightGeneric and
// SetLightFalloffParams), and the light one gives a point the way GatherSampleStandardLightSSE works it out, so a lamp
// lights GMX's surfaces as vrad would light the map's.
// Every lamp is lit as it starts in game: a named one that starts dark (spawnflags 1) is left out, any other light
// style is its normal brightness. Texture lights (lights.rad) and light_dynamic aren't baked

namespace gmx::world
{
	struct Lamp
	{
		math::Vector3d origin;
		/// In vrad's units: a lightmap luxel's linear value times 255, at a distance where the falloff is 1
		math::Vector3d intensity;
		/// A spot's: the way it points
		math::Vector3d direction{0.0, 0.0, -1.0};
		bool spot = false;
		/// A spot's inner and outer cones' cosines, and how the light fades between them
		double stopdot = 0.0;
		double stopdot2 = 0.0;
		double exponent = 0.0;
		double constantAttn = 1.0;
		double linearAttn = 0.0;
		double quadraticAttn = 0.0;
		/// The falloff stops getting smaller here
		double capDistance = 1.0e22;
		/// Faded out from start to end, for a hard falloff. None where end isn't past start
		double startFade = 0.0;
		double endFade = -1.0;
		/// _distance: how far the engine lights models with it. 0 to work it out
		double radius = 0.0;
		/// Whether its light bounces. vrad bounces only light without a light style, and vbsp gives one to a named lamp
		bool bounces = true;
	};

	std::vector<Lamp> LampsOf(std::span<const KeyValues> entities, bool hdr);

	/// How much of a lamp's intensity reaches a point at distance, with toLamp the way from the point to the lamp, before
	/// the surface's facing and anything in the way. 0 outside a spot's cone or past a hard falloff
	double LampFalloff(const Lamp& lamp, double distance, const math::Vector3d& toLamp);

	/// How far a lamp lights at all: where its brightest channel times the falloff drops under limit
	double LampReach(const Lamp& lamp, double limit);

	/// The world light vrad writes for a lamp (ExportDirectLightsToWorldLights), as the engine loads it (LoadedLight)
	ModelLight ExportedLight(const Lamp& lamp, bool hdr);
}
