#include "gmx/world/brush_faces.h"

#include <algorithm>
#include <cmath>

namespace gmx::world
{
	namespace
	{
		/// Points this close to a plane are on it
		constexpr double OnPlane = 0.01;
		/// Half the side of the square a plane's polygon starts as
		constexpr double Huge = 1e9;

		using Polygon = std::vector<math::Vector3d>;

		bool Drawn(const BrushSide& side)
		{
			return !side.material.empty() && !side.material.starts_with("tools/");
		}

		/// BaseWindingForPlane: a big square on the plane, clockwise seen from the normal's side
		Polygon SquareOn(const math::Vector3d& normal, double distance)
		{
			// the axis the normal is most along picks which way is up on the square
			int major = 0;
			for (int axis = 1; axis < 3; ++axis)
			{
				if (std::abs(normal[axis]) > std::abs(normal[major]))
					major = axis;
			}
			math::Vector3d up = major == 2 ? math::Vector3d{1.0, 0.0, 0.0} : math::Vector3d{0.0, 0.0, 1.0};
			up = math::Normalized(up - normal * math::Dot(up, normal));
			auto right = math::Cross(up, normal);
			auto centre = normal * distance;
			up = up * Huge;
			right = right * Huge;
			return {centre - right + up, centre + right + up, centre + right - up, centre - right - up};
		}

		/// The part of polygon behind the plane (dot(point, normal) <= distance)
		Polygon Behind(const Polygon& polygon, const math::Vector3d& normal, double distance)
		{
			Polygon kept;
			for (std::size_t i = 0; i < polygon.size(); ++i)
			{
				const auto& a = polygon[i];
				const auto& b = polygon[(i + 1) % polygon.size()];
				double da = math::Dot(a, normal) - distance;
				double db = math::Dot(b, normal) - distance;
				if (da <= OnPlane)
					kept.push_back(a);
				if ((da < -OnPlane && db > OnPlane) || (da > OnPlane && db < -OnPlane))
					kept.push_back(a + (b - a) * (da / (da - db)));
			}
			return kept.size() >= 3 ? kept : Polygon{};
		}

		/// Coordinates this close to a 1/64th go onto it, as vbsp snaps vertices: shared edges come out the same
		void Snap(Polygon& polygon)
		{
			for (auto& point : polygon)
			{
				for (int axis = 0; axis < 3; ++axis)
				{
					double snapped = std::round(point[axis] * 64.0) / 64.0;
					if (std::abs(point[axis] - snapped) < 1e-4)
						point[axis] = snapped;
				}
			}
		}

		/// Clockwise seen from outside: the first corner's turn goes against the normal
		void Wind(Polygon& polygon, const math::Vector3d& normal)
		{
			if (polygon.size() < 3)
				return;
			if (math::Dot(math::Cross(polygon[1] - polygon[0], polygon[2] - polygon[0]), normal) > 0.0)
				std::reverse(polygon.begin(), polygon.end());
		}
	}

	std::vector<BrushFace> FacesOf(std::span<const Brush> brushes)
	{
		std::vector<BrushFace> faces;
		for (const auto& brush : brushes)
		{
			for (std::size_t i = 0; i < brush.sides.size(); ++i)
			{
				const auto& side = brush.sides[i];
				if (!Drawn(side))
					continue;
				auto polygon = SquareOn(side.normal, side.distance);
				for (std::size_t j = 0; j < brush.sides.size() && !polygon.empty(); ++j)
				{
					if (j != i)
						polygon = Behind(polygon, brush.sides[j].normal, brush.sides[j].distance);
				}
				if (polygon.empty())
					continue;
				Snap(polygon);
				Wind(polygon, side.normal);
				faces.push_back({std::move(polygon), side.normal, &side});
			}
		}
		return faces;
	}

	std::vector<math::Vector3d> SidePolygon(std::span<const std::pair<math::Vector3d, double>> planes, std::size_t side)
	{
		auto polygon = SquareOn(planes[side].first, planes[side].second);
		for (std::size_t j = 0; j < planes.size() && !polygon.empty(); ++j)
		{
			if (j != side)
				polygon = Behind(polygon, planes[j].first, planes[j].second);
		}
		Wind(polygon, planes[side].first);
		return polygon;
	}

	std::vector<BrushFace> OutsideColumn(const BrushFace& face, const partition::Bounds& box)
	{
		// each of the column's four walls in turn: what's past it is outside, the rest goes on to the next wall
		const std::pair<math::Vector3d, double> walls[] = {
			{{-1.0, 0.0, 0.0}, -box.min.x},
			{{1.0, 0.0, 0.0}, box.max.x},
			{{0.0, -1.0, 0.0}, -box.min.y},
			{{0.0, 1.0, 0.0}, box.max.y},
		};
		std::vector<BrushFace> outside;
		Polygon rest = face.points;
		for (const auto& [normal, distance] : walls)
		{
			if (rest.empty())
				break;
			auto past = Behind(rest, -normal, -distance);
			if (!past.empty())
			{
				Wind(past, face.normal);
				outside.push_back({std::move(past), face.normal, face.side});
			}
			rest = Behind(rest, normal, distance);
		}
		return outside;
	}
}
