#pragma once

#include "gmx/math/vector.h"

#include <optional>
#include <string>
#include <string_view>

// How generated ground is textured

namespace gmx::world
{
	/// One of a material's axes on a surface, as Hammer writes a face's: s = dot(point, axis) / scale + shift
	struct TextureAxis
	{
		math::Vector3d axis{1.0, 0.0, 0.0};
		double shift = 0.0;
		double scale = 0.25;

		/// "[x y z shift] scale"
		static std::optional<TextureAxis> Parse(std::string_view text);

		double At(const math::Vector3d& point) const { return math::Dot(point, axis) / scale + shift; }
	};

	/// A flat patch of ground for drawing
	struct GroundSurface
	{
		double height = 0.0;
		std::string material;
		/// What it's made of for physics and sounds, as surfaceproperties.txt names it
		std::string surfaceProp = "default";
		TextureAxis u;
		TextureAxis v{{0.0, -1.0, 0.0}};
	};
}
