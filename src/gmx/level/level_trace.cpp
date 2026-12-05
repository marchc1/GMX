#include "gmx/level/level_trace.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace gmx::level
{
	namespace
	{
		/// CM's DIST_EPSILON
		constexpr double DistEpsilon = 0.03125;
		constexpr double NeverUpdated = -9999.0;

		struct Plane
		{
			math::Vector3d normal;
			double distance = 0.0;
			std::uint32_t material = gmxmap::NoIndex;
		};

		struct Sweep
		{
			math::Vector3d start;
			math::Vector3d end;
			math::Vector3d extents;
			bool ray = false;
			partition::Bounds bounds;
		};

		/// CM_ClipBoxToBrush (engine/cmodel.cpp)
		void ClipToBrush(const Sweep& sweep, const Plane* planes, std::size_t count, std::uint32_t contents, TraceResult& trace)
		{
			double enter = NeverUpdated;
			double leave = 1.0;
			const Plane* clip = nullptr;
			bool getOut = false;
			bool startOut = false;
			for (std::size_t i = 0; i < count; ++i)
			{
				const auto& plane = planes[i];
				double distance = plane.distance;
				if (!sweep.ray)
				{
					// pushed out for the box
					math::Vector3d offset{plane.normal.x < 0.0 ? sweep.extents.x : -sweep.extents.x,
						plane.normal.y < 0.0 ? sweep.extents.y : -sweep.extents.y, plane.normal.z < 0.0 ? sweep.extents.z : -sweep.extents.z};
					distance -= math::Dot(offset, plane.normal);
				}
				double d1 = math::Dot(sweep.start, plane.normal) - distance;
				double d2 = math::Dot(sweep.end, plane.normal) - distance;
				if (d2 > 0.0)
					getOut = true;
				if (d1 > 0.0)
					startOut = true;
				// completely in front of it: no intersection with the brush
				if (d1 > 0.0 && (d2 >= DistEpsilon || d2 >= d1))
					return;
				if (d1 <= 0.0 && d2 <= 0.0)
					continue;
				if (d1 > d2)
				{
					double fraction = std::max((d1 - DistEpsilon) / (d1 - d2), 0.0);
					if (fraction > enter)
					{
						enter = fraction;
						clip = &plane;
					}
				}
				else
				{
					double fraction = std::min((d1 + DistEpsilon) / (d1 - d2), 1.0);
					leave = std::min(leave, fraction);
				}
			}

			if (!startOut)
			{
				trace.startSolid = true;
				trace.contents = contents;
				if (!getOut)
				{
					trace.allSolid = true;
					trace.fraction = 0.0;
					trace.fractionLeftSolid = 1.0;
				}
				else if (leave != 1.0 && leave > trace.fractionLeftSolid)
				{
					trace.fractionLeftSolid = leave;
					if (trace.fraction <= leave)
					{
						trace.fraction = 1.0;
						trace.material = gmxmap::NoIndex;
					}
				}
				return;
			}
			if (enter < leave && enter > NeverUpdated && enter < trace.fraction && clip)
			{
				trace.fraction = std::max(enter, 0.0);
				trace.normal = clip->normal;
				trace.distance = clip->distance;
				trace.contents = contents;
				trace.material = clip->material;
			}
		}

		bool Overlap(const partition::Bounds& a, const partition::Bounds& b)
		{
			return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y && a.min.z <= b.max.z &&
				a.max.z >= b.min.z;
		}

		void TracePieces(const Level& level, const Sweep& sweep, std::uint32_t mask, TraceResult& trace)
		{
			std::vector<Plane> planes;
			level.ForEachTileTouching(sweep.bounds, [&](const gmxmap::Tile& tile) {
				if (trace.allSolid)
					return;
				auto corner = level.Corner(tile);
				for (std::uint32_t p = 0; p < tile.pieceCount && !trace.allSolid; ++p)
				{
					auto hullIndex = level.pieces[tile.pieceFirst + p].hull;
					const auto& hull = level.hulls[hullIndex];
					if (!(hull.contents & mask))
						continue;
					const auto& local = level.hullBounds[hullIndex];
					if (!Overlap({local.min + corner, local.max + corner}, sweep.bounds))
						continue;
					planes.clear();
					for (std::uint32_t k = 0; k < hull.planeCount; ++k)
					{
						const auto& in = level.hullData.planes[hull.planeFirst + k];
						math::Vector3d normal{in.normal[0], in.normal[1], in.normal[2]};
						planes.push_back({normal, in.distance + math::Dot(normal, corner), in.material});
					}
					ClipToBrush(sweep, planes.data(), planes.size(), hull.contents, trace);
				}
			});
		}

		/// A heightfield cell's triangle as a prism down to bottom, with the bevels a box needs (vbsp's AddBrushBevels)
		std::size_t PrismPlanes(const std::array<math::Vector3d, 3>& top, double bottom, std::uint32_t material, std::array<Plane, 20>& out)
		{
			std::size_t count = 0;
			auto has = [&](const math::Vector3d& normal) {
				for (std::size_t i = 0; i < count; ++i)
				{
					if (math::Dot(out[i].normal, normal) > 0.9999)
						return true;
				}
				return false;
			};
			std::array<math::Vector3d, 6> corners{top[0], top[1], top[2], {top[0].x, top[0].y, bottom}, {top[1].x, top[1].y, bottom},
				{top[2].x, top[2].y, bottom}};

			auto up = math::Cross(top[1] - top[0], top[2] - top[0]);
			if (up.z < 0.0)
				up = -up;
			double length = math::Length(up);
			if (!(length > 0.0))
				return 0;
			up = up / length;
			out[count++] = {up, math::Dot(up, top[0]), material};
			out[count++] = {{0.0, 0.0, -1.0}, -bottom, material};
			for (std::size_t e = 0; e < 3; ++e)
			{
				const auto& a = top[e];
				const auto& b = top[(e + 1) % 3];
				const auto& c = top[(e + 2) % 3];
				math::Vector3d side{b.y - a.y, a.x - b.x, 0.0};
				double size = math::Length(side);
				if (!(size > 0.0))
					continue;
				side = side / size;
				if (math::Dot(side, c - a) > 0.0)
					side = -side;
				if (!has(side))
					out[count++] = {side, math::Dot(side, a), material};
			}
			// box bevels
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				for (double sign : {-1.0, 1.0})
				{
					math::Vector3d normal{};
					normal[axis] = sign;
					if (has(normal))
						continue;
					double farthest = -1e300;
					for (const auto& corner : corners)
						farthest = std::max(farthest, math::Dot(normal, corner));
					out[count++] = {normal, farthest, material};
				}
			}
			// edge bevels, along the top's sloping edges
			for (std::size_t e = 0; e < 3 && count < out.size(); ++e)
			{
				auto edge = top[(e + 1) % 3] - top[e];
				for (std::size_t axis = 0; axis < 3 && count < out.size(); ++axis)
				{
					for (double sign : {-1.0, 1.0})
					{
						math::Vector3d unit{};
						unit[axis] = sign;
						auto normal = math::Cross(edge, unit);
						double size = math::Length(normal);
						if (size < 1e-6 * (1.0 + math::Length(edge)))
							continue;
						normal = normal / size;
						if (has(normal))
							continue;
						double distance = math::Dot(normal, top[e]);
						bool bevel = true;
						for (const auto& corner : corners)
						{
							if (math::Dot(normal, corner) - distance > 0.1)
							{
								bevel = false;
								break;
							}
						}
						if (bevel && count < out.size())
							out[count++] = {normal, distance, material};
					}
				}
			}
			return count;
		}

		/// The cells of a row the sweep's box can touch, from first to last
		bool RowSpan(const Sweep& sweep, double rowLow, double rowHigh, double columnX, double spacing, std::uint32_t lastCell,
			std::uint32_t& first, std::uint32_t& last)
		{
			double low = rowLow - sweep.extents.y;
			double high = rowHigh + sweep.extents.y;
			double t0 = 0.0, t1 = 1.0;
			double dy = sweep.end.y - sweep.start.y;
			if (std::abs(dy) < 1e-12)
			{
				if (sweep.start.y < low || sweep.start.y > high)
					return false;
			}
			else
			{
				double a = (low - sweep.start.y) / dy;
				double b = (high - sweep.start.y) / dy;
				t0 = std::max(t0, std::min(a, b));
				t1 = std::min(t1, std::max(a, b));
				if (t0 > t1)
					return false;
			}
			double x0 = sweep.start.x + (sweep.end.x - sweep.start.x) * t0;
			double x1 = sweep.start.x + (sweep.end.x - sweep.start.x) * t1;
			double from = (std::min(x0, x1) - sweep.extents.x - columnX) / spacing;
			double to = (std::max(x0, x1) + sweep.extents.x - columnX) / spacing;
			if (to < 0.0 || from > lastCell + 1.0)
				return false;
			first = static_cast<std::uint32_t>(std::clamp(std::floor(from), 0.0, static_cast<double>(lastCell)));
			last = static_cast<std::uint32_t>(std::clamp(std::floor(to), 0.0, static_cast<double>(lastCell)));
			return true;
		}

		void TraceGround(const Level& level, const Sweep& sweep, std::uint32_t mask, TraceResult& trace)
		{
			if (level.columns.empty() || !(mask & gmxmap::ContentsSolid))
				return;
			const auto& world = level.world;
			double spacing = world.heightSpacing;
			auto lastCell = world.samplesPerColumn - 2;
			auto x0 = level.TileIndexOf(sweep.bounds.min.x), x1 = level.TileIndexOf(sweep.bounds.max.x);
			auto y0 = level.TileIndexOf(sweep.bounds.min.y), y1 = level.TileIndexOf(sweep.bounds.max.y);
			std::array<Plane, 20> planes;
			for (auto cy = y0; cy <= y1 && !trace.allSolid; ++cy)
			{
				for (auto cx = x0; cx <= x1 && !trace.allSolid; ++cx)
				{
					const auto* column = level.ColumnAt(cx, cy);
					if (!column)
						continue;
					double low = column->record.heightMin * world.heightScale + world.heightOffset;
					double high = column->record.heightMax * world.heightScale + world.heightOffset;
					if (sweep.bounds.max.z < low - GroundDepth || sweep.bounds.min.z > high)
						continue;
					double columnX = cx * world.tileSize;
					double columnY = cy * world.tileSize;
					for (std::uint32_t j = 0; j <= lastCell && !trace.allSolid; ++j)
					{
						std::uint32_t first = 0, last = 0;
						if (!RowSpan(sweep, columnY + j * spacing, columnY + (j + 1) * spacing, columnX, spacing, lastCell, first, last))
							continue;
						for (auto i = first; i <= last && !trace.allSolid; ++i)
						{
							if (level.IsHole(*column, i, j))
								continue;
							auto p00 = level.SamplePoint(*column, i, j);
							auto p10 = level.SamplePoint(*column, i + 1, j);
							auto p11 = level.SamplePoint(*column, i + 1, j + 1);
							auto p01 = level.SamplePoint(*column, i, j + 1);
							double cellLow = std::min({p00.z, p10.z, p11.z, p01.z});
							double cellHigh = std::max({p00.z, p10.z, p11.z, p01.z});
							if (sweep.bounds.max.z < cellLow - GroundDepth || sweep.bounds.min.z > cellHigh)
								continue;
							for (const auto& triangle : {std::array{p00, p10, p11}, std::array{p00, p11, p01}})
							{
								auto count = PrismPlanes(triangle, cellLow - GroundDepth, column->record.material, planes);
								if (count)
									ClipToBrush(sweep, planes.data(), count, gmxmap::ContentsSolid, trace);
							}
						}
					}
				}
			}
		}

		void TraceSeas(const Level& level, const Sweep& sweep, std::uint32_t mask, TraceResult& trace)
		{
			for (const auto& sea : level.seas)
			{
				if (!(sea.contents & mask) || trace.allSolid)
					continue;
				partition::Bounds box{{sea.areaMin[0], sea.areaMin[1], sea.bottom}, {sea.areaMax[0], sea.areaMax[1], sea.surface}};
				if (!Overlap(box, sweep.bounds))
					continue;
				std::array<Plane, 6> planes{
					Plane{{0, 0, 1}, sea.surface, sea.surfaceMaterial},
					Plane{{0, 0, -1}, -sea.bottom, sea.surfaceMaterial},
					Plane{{1, 0, 0}, sea.areaMax[0], sea.surfaceMaterial},
					Plane{{-1, 0, 0}, -sea.areaMin[0], sea.surfaceMaterial},
					Plane{{0, 1, 0}, sea.areaMax[1], sea.surfaceMaterial},
					Plane{{0, -1, 0}, -sea.areaMin[1], sea.surfaceMaterial},
				};
				ClipToBrush(sweep, planes.data(), planes.size(), sea.contents, trace);
			}
		}

		bool InsideHull(const Level& level, const gmxmap::Hull& hull, const math::Vector3d& local)
		{
			for (std::uint32_t k = 0; k < hull.planeCount; ++k)
			{
				const auto& plane = level.hullData.planes[hull.planeFirst + k];
				if (plane.normal[0] * local.x + plane.normal[1] * local.y + plane.normal[2] * local.z - plane.distance > 0.0)
					return false;
			}
			return true;
		}
	}

	TraceResult Trace(const Level& level, const math::Vector3d& start, const math::Vector3d& delta, const math::Vector3d& extents,
		std::uint32_t mask)
	{
		Sweep sweep;
		sweep.start = start;
		sweep.end = start + delta;
		sweep.extents = extents;
		sweep.ray = extents.x == 0.0 && extents.y == 0.0 && extents.z == 0.0;
		for (std::size_t axis = 0; axis < 3; ++axis)
		{
			sweep.bounds.min[axis] = std::min(sweep.start[axis], sweep.end[axis]) - extents[axis] - 1.0;
			sweep.bounds.max[axis] = std::max(sweep.start[axis], sweep.end[axis]) + extents[axis] + 1.0;
		}
		TraceResult trace;
		TracePieces(level, sweep, mask, trace);
		if (!trace.allSolid)
			TraceGround(level, sweep, mask, trace);
		if (!trace.allSolid)
			TraceSeas(level, sweep, mask, trace);
		return trace;
	}

	std::uint32_t PointContents(const Level& level, const math::Vector3d& point)
	{
		std::uint32_t contents = 0;
		level.ForEachTileTouching({point, point}, [&](const gmxmap::Tile& tile) {
			auto corner = level.Corner(tile);
			auto local = point - corner;
			for (std::uint32_t p = 0; p < tile.pieceCount; ++p)
			{
				auto hullIndex = level.pieces[tile.pieceFirst + p].hull;
				const auto& bounds = level.hullBounds[hullIndex];
				if (local.x < bounds.min.x || local.y < bounds.min.y || local.z < bounds.min.z || local.x > bounds.max.x ||
					local.y > bounds.max.y || local.z > bounds.max.z)
					continue;
				const auto& hull = level.hulls[hullIndex];
				if (InsideHull(level, hull, local))
					contents |= hull.contents;
			}
		});
		if (auto ground = level.GroundHeight(point.x, point.y); ground && point.z < *ground && point.z > *ground - GroundDepth)
			contents |= gmxmap::ContentsSolid;
		if (!(contents & gmxmap::ContentsSolid))
		{
			for (const auto& sea : level.seas)
			{
				if (point.x >= sea.areaMin[0] && point.x <= sea.areaMax[0] && point.y >= sea.areaMin[1] && point.y <= sea.areaMax[1] &&
					point.z >= sea.bottom && point.z <= sea.surface)
					contents |= sea.contents;
			}
		}
		return contents;
	}
}
