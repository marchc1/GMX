#include "gmx/level/surface_patches.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace gmx::level
{
	namespace
	{
		struct Corner
		{
			math::Vector3d position;
			float lightmap[2] = {};
		};

		/// Front of a triangle wound clockwise seen from the front
		math::Vector3d FrontOf(const math::Vector3d& a, const math::Vector3d& b, const math::Vector3d& c)
		{
			auto normal = math::Cross(c - a, b - a);
			double length = math::Length(normal);
			return length > 0.0 ? normal / length : math::Vector3d{};
		}

		bool Overlaps(const partition::Bounds& box, const math::Vector3d& a, const math::Vector3d& b, const math::Vector3d& c)
		{
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				if (std::max({a[axis], b[axis], c[axis]}) < box.min[axis] || std::min({a[axis], b[axis], c[axis]}) > box.max[axis])
					return false;
			}
			return true;
		}

		/// Each triangle reaching into the box: its corners, front, page and bumped map width
		template <class Fn>
		void ForEachTriangle(const Level& level, const LightLayout* light, const partition::Bounds& box, Fn&& fn)
		{
			auto pageSize = [&](int page) {
				return light && page >= 0 && static_cast<std::size_t>(page) < light->pageSizes.size() ? light->pageSizes[static_cast<std::size_t>(page)]
																										: std::pair{1, 1};
			};
			level.ForEachTileTouching(box, [&](const gmxmap::Tile& tile) {
				auto corner = level.Corner(tile);
				for (std::uint32_t m = 0; m < tile.meshCount; ++m)
				{
					auto meshIndex = tile.meshFirst + m;
					const auto& mesh = level.meshes[meshIndex];
					if (mesh.flags & gmxmap::MeshTranslucent)
						continue;
					if (meshIndex < level.meshBounds.size())
					{
						const auto& local = level.meshBounds[meshIndex];
						if (!partition::Overlaps({local.min + corner, local.max + corner}, box))
							continue;
					}
					LightPlace place;
					if (light && meshIndex < light->meshes.size())
						place = light->meshes[meshIndex];
					auto [width, height] = pageSize(place.page);
					auto at = [&](std::uint32_t index) {
						const auto& v = level.vertices[mesh.vertexFirst + level.indices[mesh.indexFirst + index]];
						Corner out;
						out.position = corner + math::Vector3d{v.position[0], v.position[1], v.position[2]};
						out.lightmap[0] = static_cast<float>((place.x + v.luxel[0]) / width);
						out.lightmap[1] = static_cast<float>((place.y + v.luxel[1]) / height);
						return out;
					};
					for (std::uint32_t i = 0; i + 2 < mesh.indexCount; i += 3)
					{
						auto a = at(i), b = at(i + 1), c = at(i + 2);
						if (!Overlaps(box, a.position, b.position, c.position))
							continue;
						fn(a, b, c, FrontOf(a.position, b.position, c.position), place.page, place.mapWidth, width);
					}
				}
			});

			if (level.columns.empty())
				return;
			const auto& world = level.world;
			double spacing = world.heightSpacing;
			auto cells = static_cast<std::int64_t>(world.samplesPerColumn) - 1;
			for (auto cy = level.TileIndexOf(box.min.y); cy <= level.TileIndexOf(box.max.y); ++cy)
			{
				for (auto cx = level.TileIndexOf(box.min.x); cx <= level.TileIndexOf(box.max.x); ++cx)
				{
					const auto* column = level.ColumnAt(cx, cy);
					if (!column)
						continue;
					double low = column->record.heightMin * world.heightScale + world.heightOffset;
					double high = column->record.heightMax * world.heightScale + world.heightOffset;
					if (high < box.min.z || low > box.max.z)
						continue;
					auto columnIndex = static_cast<std::size_t>(column - level.columns.data());
					LightPlace place;
					if (light && columnIndex < light->columns.size())
						place = light->columns[columnIndex];
					auto [width, height] = pageSize(place.page);
					double groundSpacing = light && light->groundSpacing > 0.0 ? light->groundSpacing : 1.0;
					double x0 = cx * world.tileSize, y0 = cy * world.tileSize;
					auto i0 = static_cast<std::int64_t>(std::clamp(std::floor((box.min.x - x0) / spacing), 0.0, static_cast<double>(cells - 1)));
					auto i1 = static_cast<std::int64_t>(std::clamp(std::floor((box.max.x - x0) / spacing), 0.0, static_cast<double>(cells - 1)));
					auto j0 = static_cast<std::int64_t>(std::clamp(std::floor((box.min.y - y0) / spacing), 0.0, static_cast<double>(cells - 1)));
					auto j1 = static_cast<std::int64_t>(std::clamp(std::floor((box.max.y - y0) / spacing), 0.0, static_cast<double>(cells - 1)));
					auto sample = [&](std::int64_t i, std::int64_t j) {
						Corner out;
						out.position = level.SamplePoint(*column, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j));
						out.lightmap[0] = static_cast<float>((place.x + (out.position.x - x0) / groundSpacing + 0.5) / width);
						out.lightmap[1] = static_cast<float>((place.y + (out.position.y - y0) / groundSpacing + 0.5) / height);
						return out;
					};
					for (auto j = j0; j <= j1; ++j)
					{
						for (auto i = i0; i <= i1; ++i)
						{
							if (level.IsHole(*column, static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j)))
								continue;
							auto s00 = sample(i, j), s10 = sample(i + 1, j), s11 = sample(i + 1, j + 1), s01 = sample(i, j + 1);
							// clockwise seen from above: east of the diagonal, then north of it
							for (const auto& [a, b, c] : {std::tuple{s00, s11, s10}, std::tuple{s00, s01, s11}})
							{
								if (Overlaps(box, a.position, b.position, c.position))
									fn(a, b, c, FrontOf(a.position, b.position, c.position), place.page, place.mapWidth, width);
							}
						}
					}
				}
			}
		}

		Corner Between(const Corner& a, const Corner& b, double t)
		{
			Corner out;
			out.position = a.position + (b.position - a.position) * t;
			for (int k = 0; k < 2; ++k)
				out.lightmap[k] = static_cast<float>(a.lightmap[k] + (b.lightmap[k] - a.lightmap[k]) * t);
			return out;
		}

		/// Sutherland-Hodgman, one plane at a time
		void Cut(std::vector<Corner>& polygon, std::span<const ClipPlane> planes)
		{
			std::vector<Corner> next;
			for (const auto& plane : planes)
			{
				if (polygon.empty())
					return;
				next.clear();
				for (std::size_t k = 0; k < polygon.size(); ++k)
				{
					const auto& a = polygon[k];
					const auto& b = polygon[(k + 1) % polygon.size()];
					double da = math::Dot(plane.normal, a.position) + plane.distance;
					double db = math::Dot(plane.normal, b.position) + plane.distance;
					if (da >= 0.0)
						next.push_back(a);
					if ((da >= 0.0) != (db >= 0.0))
						next.push_back(Between(a, b, da / (da - db)));
				}
				polygon.swap(next);
			}
		}

		math::Vector3d ClosestOnTriangle(const math::Vector3d& p, const math::Vector3d& a, const math::Vector3d& b, const math::Vector3d& c)
		{
			auto ab = b - a, ac = c - a, ap = p - a;
			double d1 = math::Dot(ab, ap), d2 = math::Dot(ac, ap);
			if (d1 <= 0.0 && d2 <= 0.0)
				return a;
			auto bp = p - b;
			double d3 = math::Dot(ab, bp), d4 = math::Dot(ac, bp);
			if (d3 >= 0.0 && d4 <= d3)
				return b;
			double vc = d1 * d4 - d3 * d2;
			if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0)
				return a + ab * (d1 / (d1 - d3));
			auto cp = p - c;
			double d5 = math::Dot(ab, cp), d6 = math::Dot(ac, cp);
			if (d6 >= 0.0 && d5 <= d6)
				return c;
			double vb = d5 * d2 - d1 * d6;
			if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0)
				return a + ac * (d2 / (d2 - d6));
			double va = d3 * d6 - d5 * d4;
			if (va <= 0.0 && (d4 - d3) >= 0.0 && (d5 - d6) >= 0.0)
				return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
			double denominator = 1.0 / (va + vb + vc);
			return a + ab * (vb * denominator) + ac * (vc * denominator);
		}
	}

	std::vector<Patch> ClipSurfaces(const Level& level, const LightLayout& light, const partition::Bounds& box,
		std::span<const ClipPlane> planes, const math::Vector3d& facing, double minFacing)
	{
		std::vector<Patch> patches;
		std::vector<Corner> polygon;
		ForEachTriangle(level, &light, box,
			[&](const Corner& a, const Corner& b, const Corner& c, const math::Vector3d& normal, int page, int mapWidth, int pageWidth) {
				if (math::Dot(normal, facing) < minFacing)
					return;
				polygon = {a, b, c};
				Cut(polygon, planes);
				if (polygon.size() < 3)
					return;
				auto found = std::ranges::find(patches, page, &Patch::page);
				auto& patch = found != patches.end() ? *found : patches.emplace_back(Patch{page, {}, {}});
				float offset = static_cast<float>(mapWidth) / static_cast<float>(pageWidth);
				auto vertex = [&](const Corner& corner) {
					return PatchVertex{corner.position, {corner.lightmap[0], corner.lightmap[1]}, offset};
				};
				for (std::size_t k = 1; k + 1 < polygon.size(); ++k)
				{
					patch.vertices.push_back(vertex(polygon[0]));
					patch.vertices.push_back(vertex(polygon[k]));
					patch.vertices.push_back(vertex(polygon[k + 1]));
					patch.normals.push_back(normal.ToFloat());
				}
			});
		return patches;
	}

	std::optional<math::Vector3d> NearestSurfaceNormal(const Level& level, const math::Vector3d& point, double reach)
	{
		math::Vector3d extent{reach, reach, reach};
		std::optional<math::Vector3d> best;
		double nearest = reach * reach;
		ForEachTriangle(level, nullptr, {point - extent, point + extent},
			[&](const Corner& a, const Corner& b, const Corner& c, const math::Vector3d& normal, int, int, int) {
				if (math::LengthSqr(normal) == 0.0)
					return;
				double distance = math::LengthSqr(ClosestOnTriangle(point, a.position, b.position, c.position) - point);
				if (distance <= nearest)
				{
					nearest = distance;
					best = normal;
				}
			});
		return best;
	}
}
