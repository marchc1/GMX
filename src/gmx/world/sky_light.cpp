#include "gmx/world/sky_light.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace gmx::world
{
	namespace
	{
		// vrad's "angle" values for straight up and down
		constexpr double AngleUp = -1.0;
		constexpr double AngleDown = -2.0;

		double Radians(double degrees)
		{
			return degrees / 180.0 * std::numbers::pi;
		}

		/// LightForString: "r g b [scale]", or an LDR and an HDR four
		std::optional<math::Vector3d> LightOf(std::string_view text, bool hdr)
		{
			double v[8] = {};
			auto numbers = NumbersIn(text);
			int count = static_cast<int>(std::min<std::size_t>(numbers.size(), 8));
			std::copy_n(numbers.begin(), count, v);
			if (count == 8)
			{
				if (hdr)
					std::copy(v + 4, v + 8, v);
				count = 4;
			}
			if (count != 1 && count != 3 && count != 4)
				return std::nullopt;
			if (v[0] < 0.0 || v[1] < 0.0 || v[2] < 0.0 || v[3] < 0.0)
				return std::nullopt;
			auto linear = [](double c) { return std::pow(c / 255.0, 2.2) * 255.0; };
			if (count == 1)
				return math::Vector3d{linear(v[0]), linear(v[0]), linear(v[0])};
			math::Vector3d light{linear(v[0]), linear(v[1]), linear(v[2])};
			if (count == 4)
				light = light * (v[3] / 255.0);
			return light;
		}

		std::optional<math::Vector3d> LightKey(const KeyValues& e, std::string_view key, bool hdr)
		{
			auto text = e.Get(key);
			return text ? LightOf(*text, hdr) : std::nullopt;
		}

		/// SetupLightNormalFromProps
		math::Vector3d DirectionOf(const KeyValues& e)
		{
			double pitchKey = e.Number("pitch").value_or(0.0);
			double angle = e.Number("angle").value_or(0.0);
			double anglesPitch = 0.0;
			double anglesYaw = 0.0;
			if (auto angles = e.Get("angles"))
			{
				auto numbers = NumbersIn(*angles);
				if (numbers.size() >= 2)
				{
					anglesPitch = numbers[0];
					anglesYaw = numbers[1];
				}
			}
			math::Vector3d direction{};
			if (angle == AngleUp)
				direction = {0.0, 0.0, 1.0};
			else if (angle == AngleDown)
				direction = {0.0, 0.0, -1.0};
			else
			{
				if (angle == 0.0)
					angle = anglesYaw;
				direction = {std::cos(Radians(angle)), std::sin(Radians(angle)), 0.0};
			}
			double pitch = pitchKey != 0.0 ? pitchKey : anglesPitch;
			direction.z = std::sin(Radians(pitch));
			direction.x *= std::cos(Radians(pitch));
			direction.y *= std::cos(Radians(pitch));
			return direction;
		}
	}

	// ParseLightGeneric and ParseLightEnvironment
	std::optional<SkyLight> SkyLightOf(std::span<const KeyValues> entities, bool hdr)
	{
		for (const auto& e : entities)
		{
			if (e.Get("classname") != "light_environment")
				continue;
			SkyLight sky;
			sky.direction = DirectionOf(e);
			auto sun = hdr ? LightKey(e, "_lightHDR", hdr) : std::nullopt;
			sky.sun = sun ? *sun : LightKey(e, "_light", hdr).value_or(math::Vector3d{});
			if (hdr)
				sky.sun = sky.sun * e.Number("_lightscaleHDR").value_or(1.0);

			auto ambient = hdr ? LightKey(e, "_ambientHDR", hdr) : std::nullopt;
			if (!ambient)
				ambient = LightKey(e, "_ambient", hdr);
			sky.ambient = ambient ? *ambient : sky.sun * 0.5;
			if (hdr)
				sky.ambient = sky.ambient * e.Number("_AmbientScaleHDR").value_or(1.0);
			sky.sunSpread = std::sin(Radians(e.Number("SunSpreadAngle").value_or(0.0)));
			return sky;
		}
		return std::nullopt;
	}

	std::array<math::Vector3d, 6> OpenGroundAmbient(const SkyLight& sky, double groundReflectivity)
	{
		auto above = sky.ambient * (1.0 / 255.0);
		auto below = OpenGroundLight(sky, {0.0, 0.0, 1.0}) * groundReflectivity;
		auto side = (above + below) * 0.5;
		return {side, side, side, side, above, below};
	}

	math::Vector3d OpenGroundLight(const SkyLight& sky, const math::Vector3d& normal)
	{
		double facing = std::max(0.0, -math::Dot(normal, sky.direction));
		return (sky.sun * facing + sky.ambient) * (1.0 / 255.0);
	}
}
