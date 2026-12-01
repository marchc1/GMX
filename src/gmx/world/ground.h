#pragma once

#include "gmx/math/vector.h"

#include <optional>
#include <string>
#include <string_view>

// The ground a world's generator makes, everywhere outside its BSP-inserts

namespace gmx::world
{
	struct GroundHit
	{
		/// Along the sweep, 1 for no hit
		double fraction = 1.0;
		bool startSolid = false;
		bool allSolid = false;
		math::Vector3d normal{0.0, 0.0, 1.0};
		/// The hit plane's distance from the world's origin, along normal
		double distance = 0.0;
	};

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

	class Ground
	{
	public:
		virtual ~Ground() = default;

		/// Sweeps a box, centred on start with half sizes extents, along delta
		virtual GroundHit Trace(const math::Vector3d& start, const math::Vector3d& delta, const math::Vector3d& extents) const = 0;

		virtual bool Solid(const math::Vector3d& point) const = 0;

		/// The ground's top between lo and hi, if it's there
		virtual std::optional<GroundSurface> SurfaceIn(const math::Vector3d& lo, const math::Vector3d& hi) const = 0;
	};
}
