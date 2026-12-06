#include "gmx/world/lamps.h"

#include "gmx/world/sky_light.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <utility>

namespace gmx::world
{
	namespace
	{
		/// EQUAL_EPSILON
		constexpr double EqualEpsilon = 0.001;
		/// spawnflags: a named light that starts dark
		constexpr int InitiallyDark = 1;
		/// Past this a lamp's light isn't looked for, however slowly it falls off
		constexpr double FarthestReach = 1048576.0;

		/// SolveInverseQuadratic: a, b and c where a x^2 + b x + c = y through three points
		bool SolveInverseQuadratic(float x1, float y1, float x2, float y2, float x3, float y3, float& a, float& b, float& c)
		{
			float det = (x1 - x2) * (x1 - x3) * (x2 - x3);
			if (det == 0.0f)
				return false;
			a = (x3 * (-y1 + y2) + x2 * (y1 - y3) + x1 * (-y2 + y3)) / det;
			b = (x3 * x3 * (y1 - y2) + x1 * x1 * (y2 - y3) + x2 * x2 * (-y1 + y3)) / det;
			c = (x1 * x3 * (-x1 + x3) * y2 + x2 * x2 * (x3 * y1 - x1 * y3) + x2 * (-(x3 * x3 * y1) + x1 * x1 * y3)) / det;
			return true;
		}

		/// SolveInverseQuadraticMonotonic: the middle point eased toward the straight line until the curve keeps going one way
		bool SolveInverseQuadraticMonotonic(float x1, float y1, float x2, float y2, float x3, float y3, float& a, float& b, float& c)
		{
			if (x1 > x2)
			{
				std::swap(x1, x2);
				std::swap(y1, y2);
			}
			if (x2 > x3)
			{
				std::swap(x2, x3);
				std::swap(y2, y3);
			}
			if (x1 > x2)
			{
				std::swap(x1, x2);
				std::swap(y1, y2);
			}
			for (float blend = 0.0f; blend <= 1.0f; blend += 0.05f)
			{
				// FLerp(y1, y3, x1, x3, x2)
				float straight = y1 + (y3 - y1) * (x2 - x1) / (x3 - x1);
				float middle = (1.0f - blend) * y2 + blend * straight;
				if (!SolveInverseQuadratic(x1, y1, x2, middle, x3, y3, a, b, c))
					return false;
				float derivative = 2.0f * a + b;
				if (y1 < y2 && y2 < y3)
				{
					if (derivative >= 0.0f)
						return true;
				}
				else if (y1 > y2 && y2 > y3)
				{
					if (derivative <= 0.0f)
						return true;
				}
				else
					return true;
			}
			return true;
		}

		const KeyValues* Named(std::span<const KeyValues> entities, std::string_view name)
		{
			for (const auto& e : entities)
			{
				if (e.Get("targetname") == name)
					return &e;
			}
			return nullptr;
		}

		math::Vector3d OriginOf(const KeyValues& e)
		{
			auto numbers = e.Get("origin") ? NumbersIn(*e.Get("origin")) : std::vector<double>{};
			return numbers.size() >= 3 ? math::Vector3d{numbers[0], numbers[1], numbers[2]} : math::Vector3d{};
		}

		/// ParseLightGeneric. Nullopt for a lamp without a colour
		std::optional<Lamp> Generic(std::span<const KeyValues> entities, const KeyValues& e, bool hdr)
		{
			Lamp lamp;
			lamp.origin = OriginOf(e);
			auto intensity = hdr ? LightKey(e, "_lightHDR", hdr) : std::nullopt;
			if (!intensity)
				intensity = LightKey(e, "_light", hdr);
			if (!intensity)
				return std::nullopt;
			lamp.intensity = *intensity;
			const KeyValues* target = nullptr;
			if (auto name = e.Get("target"); name && !name->empty())
				target = Named(entities, *name);
			if (target)
				lamp.direction = math::Normalized(OriginOf(*target) - lamp.origin);
			else
				lamp.direction = LightDirectionOf(e);
			if (hdr)
				lamp.intensity = lamp.intensity * e.Number("_lightscaleHDR").value_or(1.0);
			return lamp;
		}

		/// SetLightFalloffParams
		void Falloff(const KeyValues& e, Lamp& lamp)
		{
			double d50 = e.Number("_fifty_percent_distance").value_or(0.0);
			lamp.startFade = 0.0;
			lamp.endFade = -1.0;
			lamp.capDistance = 1.0e22;
			if (d50 != 0.0)
			{
				double d0 = e.Number("_zero_percent_distance").value_or(0.0);
				if (d0 < d50)
					d0 = 2.0 * d50;
				float a = 0.0f, b = 1.0f, c = 0.0f;
				SolveInverseQuadraticMonotonic(0.0f, 1.0f, static_cast<float>(d50), 2.0f, static_cast<float>(d0), 256.0f, a, b, c);
				// at least the fifty percent distance right, where keeping it monotonic moved the curve
				float v50 = c + static_cast<float>(d50) * (b + static_cast<float>(d50) * a);
				float scale = 2.0f / v50;
				lamp.quadraticAttn = a * scale;
				lamp.linearAttn = b * scale;
				lamp.constantAttn = c * scale;
				if (e.Number("_hardfalloff").value_or(0.0) != 0.0)
				{
					lamp.endFade = d0;
					lamp.startFade = 0.75 * d0 + 0.25 * d50;
				}
				else if (std::abs(lamp.quadraticAttn) > 0.0)
				{
					// where the curve would start getting brighter again: held there, faded out by ten times that
					double turn = lamp.linearAttn / (-2.0 * lamp.quadraticAttn);
					if (turn > 0.0)
					{
						lamp.capDistance = turn;
						lamp.startFade = turn;
						lamp.endFade = 10.0 * turn;
					}
				}
				return;
			}
			auto atLeastEpsilon = [](double value) { return value < EqualEpsilon ? 0.0 : value; };
			lamp.constantAttn = atLeastEpsilon(e.Number("_constant_attn").value_or(0.0));
			lamp.linearAttn = atLeastEpsilon(e.Number("_linear_attn").value_or(0.0));
			lamp.quadraticAttn = atLeastEpsilon(e.Number("_quadratic_attn").value_or(0.0));
			lamp.radius = e.Number("_distance").value_or(0.0);
			if (lamp.constantAttn == 0.0 && lamp.linearAttn == 0.0 && lamp.quadraticAttn == 0.0)
				lamp.constantAttn = 1.0;
			// the colour is the brightness at 100 units
			double ratio = lamp.constantAttn + 100.0 * lamp.linearAttn + 100.0 * 100.0 * lamp.quadraticAttn;
			if (ratio > 0.0)
				lamp.intensity = lamp.intensity * ratio;
		}

		double Radians(double degrees)
		{
			return degrees / 180.0 * std::numbers::pi;
		}
	}

	std::vector<Lamp> LampsOf(std::span<const KeyValues> entities, bool hdr)
	{
		std::vector<Lamp> lamps;
		for (const auto& e : entities)
		{
			auto classname = e.Get("classname");
			bool spot = classname == "light_spot";
			if (!spot && classname != "light")
				continue;
			if (e.Get("targetname") && !e.Get("targetname")->empty() &&
				(static_cast<int>(e.Number("spawnflags").value_or(0.0)) & InitiallyDark))
				continue;
			auto lamp = Generic(entities, e, hdr);
			if (!lamp)
				continue;
			if (spot)
			{
				// ParseLightSpot
				double inner = e.Number("_inner_cone").value_or(0.0);
				if (inner == 0.0)
					inner = 10.0;
				double outer = e.Number("_cone").value_or(0.0);
				if (outer == 0.0)
					outer = inner;
				outer = std::max(outer, inner);
				if (inner == 180.0 && outer == 180.0)
					lamp->spot = false;
				else
				{
					lamp->spot = true;
					lamp->stopdot = std::cos(Radians(std::min(inner, 90.0)));
					lamp->stopdot2 = std::cos(Radians(std::min(outer, 90.0)));
					lamp->exponent = e.Number("_exponent").value_or(0.0);
				}
			}
			Falloff(e, *lamp);
			lamp->bounces = e.Number("style").value_or(0.0) == 0.0;
			lamps.push_back(*lamp);
		}
		return lamps;
	}

	double LampFalloff(const Lamp& lamp, double distance, const math::Vector3d& toLamp)
	{
		bool hard = lamp.endFade > lamp.startFade;
		if (hard && distance > lamp.endFade)
			return 0.0;
		double d = std::max(distance, 1.0);
		double evaluated = std::min(d, lamp.capDistance);
		double falloff = 1.0 / (lamp.constantAttn + lamp.linearAttn * evaluated + lamp.quadraticAttn * evaluated * evaluated);
		if (lamp.spot)
		{
			double dot2 = -math::Dot(toLamp, lamp.direction);
			if (dot2 <= lamp.stopdot2)
				return 0.0;
			falloff *= dot2;
			if (dot2 <= lamp.stopdot)
			{
				double mult = std::clamp((dot2 - lamp.stopdot2) / (lamp.stopdot - lamp.stopdot2), 0.0, 1.0);
				if (lamp.exponent != 0.0 && lamp.exponent != 1.0)
					mult = std::pow(mult, lamp.exponent);
				falloff *= mult;
			}
		}
		if (hard)
		{
			// QuinticInterpolatingPolynomial
			double t = 1.0 - std::clamp((d - lamp.startFade) / (lamp.endFade - lamp.startFade), 0.0, 1.0);
			falloff *= t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
		}
		return falloff > 0.0 ? falloff : 0.0;
	}

	double LampReach(const Lamp& lamp, double limit)
	{
		double brightest = std::max({lamp.intensity.x, lamp.intensity.y, lamp.intensity.z});
		auto at = [&](double d) { return brightest * LampFalloff(lamp, d, -lamp.direction); };
		if (at(FarthestReach) >= limit)
			return FarthestReach;
		double low = 1.0, high = FarthestReach;
		if (at(low) < limit)
			return low;
		for (int step = 0; step < 64; ++step)
		{
			double middle = std::sqrt(low * high);
			(at(middle) < limit ? high : low) = middle;
		}
		return high;
	}

	ModelLight ExportedLight(const Lamp& lamp, bool hdr)
	{
		ModelLight light;
		light.origin = lamp.origin;
		// the lump has a luxel's linear value
		light.intensity = (lamp.intensity * (1.0 / 255.0)).ToFloat();
		light.normal = lamp.direction.ToFloat();
		light.type = lamp.spot ? EmitSpotlight : EmitPoint;
		light.stopdot = static_cast<float>(lamp.stopdot);
		light.stopdot2 = static_cast<float>(lamp.stopdot2);
		light.exponent = static_cast<float>(lamp.exponent);
		light.radius = static_cast<float>(lamp.radius);
		light.constantAttn = static_cast<float>(lamp.constantAttn);
		light.linearAttn = static_cast<float>(lamp.linearAttn);
		light.quadraticAttn = static_cast<float>(lamp.quadraticAttn);
		return LoadedLight(light, hdr);
	}
}
