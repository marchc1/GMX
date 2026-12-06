#include "gmx/level/level_light.h"

#include "gmx/level/level_bounce.h"
#include "gmx/level/view_basis.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <numbers>
#include <optional>
#include <thread>
#include <unordered_map>

namespace gmx::level
{
	namespace
	{
		/// Texels around a point that soften its shadow's edge: (2 * Soften + 1) squared
		constexpr int Soften = 1;
		/// A depth map is at most this many texels on a side, coarser texels past it
		constexpr int MaxDepthTexels = 2048;
		/// How far under a sea a column's top is when it's lit coarsely
		constexpr double SubmergedDepth = 64.0;

		/// Directions the sky is looked for in
		constexpr int SkyDirectionCount = 24;
		/// World units between the sky's depth map texels
		constexpr double SkyTexel = 128.0;
		/// Around a tile's meshes they're twice its finest luxel, at least this and at most SkyTexel
		constexpr double MeshSkyTexel = 32.0;
		/// How far around a surface things can hide the sky from it
		constexpr double SkyReach = 16384.0;
		/// The sky is looked for from every this many ground texels. The texels between take it from those around
		constexpr int SkyStep = 2;

		/// A lamp's light under this much of a luxel's value times 255 isn't worth working out
		constexpr double LampLimit = 0.5;
		/// A lamp's shadow map is a texel per this many units of its reach on a side, within these
		constexpr double LampTexelAtReach = 8.0;
		constexpr int MinLampTexels = 32;
		constexpr int MaxLampTexels = 512;
		/// Nothing nearer a lamp than this is in its shadow maps
		constexpr double LampNear = 1.0;

		/// Spread evenly over the sky, toward it: a golden angle apart around, even steps of height
		const std::array<math::Vector3d, SkyDirectionCount>& SkyDirections()
		{
			static const auto directions = [] {
				std::array<math::Vector3d, SkyDirectionCount> out;
				const double golden = std::numbers::pi * (3.0 - std::sqrt(5.0));
				for (int k = 0; k < SkyDirectionCount; ++k)
				{
					double z = 1.0 - (k + 0.5) / SkyDirectionCount;
					double r = std::sqrt(1.0 - z * z);
					out[static_cast<std::size_t>(k)] = {r * std::cos(golden * k), r * std::sin(golden * k), z};
				}
				return out;
			}();
			return directions;
		}

		/// A box's corners seen from the sun: across and along
		struct Footprint
		{
			double u0 = 1e300, v0 = 1e300, u1 = -1e300, v1 = -1e300;
			double near = 1e300, far = -1e300;

			void Add(const ViewBasis& basis, const math::Vector3d& p)
			{
				double u = math::Dot(p, basis.u), v = math::Dot(p, basis.v), d = math::Dot(p, basis.along);
				u0 = std::min(u0, u);
				v0 = std::min(v0, v);
				u1 = std::max(u1, u);
				v1 = std::max(v1, v);
				near = std::min(near, d);
				far = std::max(far, d);
			}

			static Footprint Of(const ViewBasis& basis, const partition::Bounds& bounds)
			{
				Footprint footprint;
				for (int corner = 0; corner < 8; ++corner)
					footprint.Add(basis, {corner & 1 ? bounds.max.x : bounds.min.x, corner & 2 ? bounds.max.y : bounds.min.y,
						corner & 4 ? bounds.max.z : bounds.min.z});
				return footprint;
			}

			bool Overlaps(const Footprint& other) const
			{
				return u0 <= other.u1 && u1 >= other.u0 && v0 <= other.v1 && v1 >= other.v0;
			}
		};

		/// The world from the sun over a footprint: per texel the nearest depth of anything drawn
		class DepthMap
		{
		public:
			DepthMap(const ViewBasis& basis, const Footprint& area, double texel)
				: basis_(basis), u0_(area.u0), v0_(area.v0), reference_(area.near), texel_(texel)
			{
				width_ = std::max(1, static_cast<int>(std::ceil((area.u1 - area.u0) / texel)));
				height_ = std::max(1, static_cast<int>(std::ceil((area.v1 - area.v0) / texel)));
				depth_.assign(static_cast<std::size_t>(width_) * height_, std::numeric_limits<float>::infinity());
			}

			void Triangle(const math::Vector3d& a, const math::Vector3d& b, const math::Vector3d& c)
			{
				std::array<double, 3> x, y, z;
				const math::Vector3d* points[3] = {&a, &b, &c};
				for (int i = 0; i < 3; ++i)
				{
					x[i] = (math::Dot(*points[i], basis_.u) - u0_) / texel_;
					y[i] = (math::Dot(*points[i], basis_.v) - v0_) / texel_;
					z[i] = math::Dot(*points[i], basis_.along) - reference_;
				}
				double area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
				if (std::abs(area) < 1e-12)
					return;
				int minX = std::max(0, static_cast<int>(std::floor(std::min({x[0], x[1], x[2]}))));
				int maxX = std::min(width_ - 1, static_cast<int>(std::floor(std::max({x[0], x[1], x[2]}))));
				int minY = std::max(0, static_cast<int>(std::floor(std::min({y[0], y[1], y[2]}))));
				int maxY = std::min(height_ - 1, static_cast<int>(std::floor(std::max({y[0], y[1], y[2]}))));
				for (int py = minY; py <= maxY; ++py)
				{
					for (int px = minX; px <= maxX; ++px)
					{
						double cx = px + 0.5, cy = py + 0.5;
						double w0 = ((x[1] - cx) * (y[2] - cy) - (x[2] - cx) * (y[1] - cy)) / area;
						double w1 = ((x[2] - cx) * (y[0] - cy) - (x[0] - cx) * (y[2] - cy)) / area;
						double w2 = 1.0 - w0 - w1;
						if (w0 < 0.0 || w1 < 0.0 || w2 < 0.0)
							continue;
						auto depth = static_cast<float>(w0 * z[0] + w1 * z[1] + w2 * z[2]);
						auto& at = depth_[static_cast<std::size_t>(py) * width_ + px];
						at = std::min(at, depth);
					}
				}
			}

			/// How much of the light a point sees, 0 to 1, the soft edge's share of texels around it
			double Visible(const math::Vector3d& point, double bias, int soften = Soften) const
			{
				double x = (math::Dot(point, basis_.u) - u0_) / texel_;
				double y = (math::Dot(point, basis_.v) - v0_) / texel_;
				double depth = math::Dot(point, basis_.along) - reference_ - bias;
				int cx = static_cast<int>(std::floor(x)), cy = static_cast<int>(std::floor(y));
				int lit = 0, total = 0;
				for (int dy = -soften; dy <= soften; ++dy)
				{
					for (int dx = -soften; dx <= soften; ++dx)
					{
						int px = cx + dx, py = cy + dy;
						++total;
						if (px < 0 || py < 0 || px >= width_ || py >= height_ ||
							depth <= depth_[static_cast<std::size_t>(py) * width_ + px])
							++lit;
					}
				}
				return static_cast<double>(lit) / total;
			}

			/// How much of the light a surface's point sees. The point is moved off the surface along its normal, far enough
			/// that the surface's own depth in every texel compared stays behind it
			double SurfaceVisible(const math::Vector3d& point, const math::Vector3d& normal, int soften = Soften) const
			{
				double facing = -math::Dot(normal, basis_.along);
				double sine = std::sqrt(std::max(0.0, 1.0 - facing * facing));
				// the farthest texel centre compared, across the light
				double across = (soften + 0.5) * std::numbers::sqrt2 * texel_;
				return Visible(point + normal * (across * sine), 1.0, soften);
			}

			double Texel() const { return texel_; }

		private:
			ViewBasis basis_;
			double u0_, v0_, reference_, texel_;
			int width_ = 0, height_ = 0;
			std::vector<float> depth_;
		};

		enum class CasterKind
		{
			Meshes,
			Column,
			Instances,
		};

		struct Caster
		{
			CasterKind kind;
			std::uint32_t index;
			/// From the sun
			Footprint footprint;
			partition::Bounds bounds;
		};

		partition::Bounds ColumnBounds(const Level& level, const Column& column)
		{
			const auto& world = level.world;
			double low = column.record.heightMin * world.heightScale + world.heightOffset;
			double high = column.record.heightMax * world.heightScale + world.heightOffset;
			math::Vector3d corner{column.record.index[0] * world.tileSize, column.record.index[1] * world.tileSize, 0.0};
			return {{corner.x, corner.y, low}, {corner.x + world.tileSize, corner.y + world.tileSize, high}};
		}

		/// An instance's model-to-world rotation and scale, rows
		std::array<math::Vector3d, 3> InstanceMatrix(const gmxmap::Instance& instance)
		{
			double x = instance.rotation[0], y = instance.rotation[1], z = instance.rotation[2], w = instance.rotation[3];
			double s = instance.scale;
			return {math::Vector3d{1.0 - 2.0 * (y * y + z * z), 2.0 * (x * y - w * z), 2.0 * (x * z + w * y)} * s,
				math::Vector3d{2.0 * (x * y + w * z), 1.0 - 2.0 * (x * x + z * z), 2.0 * (y * z - w * x)} * s,
				math::Vector3d{2.0 * (x * z - w * y), 2.0 * (y * z + w * x), 1.0 - 2.0 * (x * x + y * y)} * s};
		}

		/// Everything that can cast, and which are where from the sun: a grid of tile sized cells across the sun's view
		class Casters
		{
		public:
			Casters(const Level& level, const ViewBasis& basis) : level_(level), basis_(basis)
			{
				for (std::uint32_t t = 0; t < level.tiles.size(); ++t)
				{
					const auto& tile = level.tiles[t];
					auto bounds = level.BoundsOf(tile);
					auto footprint = Footprint::Of(basis, bounds);
					bool opaque = false;
					for (std::uint32_t m = 0; m < tile.meshCount && !opaque; ++m)
						opaque = BlocksLight(level, level.meshes[tile.meshFirst + m]);
					if (opaque)
						Add({CasterKind::Meshes, t, footprint, bounds});
					if (tile.instanceCount)
						Add({CasterKind::Instances, t, footprint, bounds});
				}
				for (std::uint32_t c = 0; c < level.columns.size(); ++c)
				{
					auto bounds = ColumnBounds(level, level.columns[c]);
					Add({CasterKind::Column, c, Footprint::Of(basis, bounds), bounds});
				}
			}

			/// Those whose bounds reach into the box, across x and y, and up past its bottom
			std::vector<const Caster*> Near(const partition::Bounds& box) const
			{
				std::vector<const Caster*> found;
				std::vector<bool> seen(casters_.size());
				for (auto y = Cell(box.min.y); y <= Cell(box.max.y); ++y)
				{
					for (auto x = Cell(box.min.x); x <= Cell(box.max.x); ++x)
					{
						auto cell = worldCells_.find(Key(x, y));
						if (cell == worldCells_.end())
							continue;
						for (auto index : cell->second)
						{
							if (seen[index])
								continue;
							seen[index] = true;
							const auto& caster = casters_[index];
							if (caster.bounds.max.z > box.min.z && caster.bounds.min.x <= box.max.x && caster.bounds.max.x >= box.min.x &&
								caster.bounds.min.y <= box.max.y && caster.bounds.max.y >= box.min.y)
								found.push_back(&caster);
						}
					}
				}
				return found;
			}

			/// Those that can cast into the area, before limit along the sun
			template <class Fn>
			void ForEachInto(const Footprint& area, Fn&& fn) const
			{
				std::vector<bool> seen(casters_.size());
				for (auto y = Cell(area.v0); y <= Cell(area.v1); ++y)
				{
					for (auto x = Cell(area.u0); x <= Cell(area.u1); ++x)
					{
						auto found = cells_.find(Key(x, y));
						if (found == cells_.end())
							continue;
						for (auto index : found->second)
						{
							if (seen[index])
								continue;
							seen[index] = true;
							const auto& caster = casters_[index];
							if (caster.footprint.Overlaps(area) && caster.footprint.near <= area.far)
								fn(caster);
						}
					}
				}
			}

		private:
			std::int64_t Cell(double coordinate) const { return static_cast<std::int64_t>(std::floor(coordinate / level_.world.tileSize)); }
			static std::uint64_t Key(std::int64_t x, std::int64_t y)
			{
				return (static_cast<std::uint64_t>(x) << 32) ^ static_cast<std::uint64_t>(y & 0xffffffff);
			}

			void Add(const Caster& caster)
			{
				auto index = static_cast<std::uint32_t>(casters_.size());
				casters_.push_back(caster);
				for (auto y = Cell(caster.footprint.v0); y <= Cell(caster.footprint.v1); ++y)
					for (auto x = Cell(caster.footprint.u0); x <= Cell(caster.footprint.u1); ++x)
						cells_[Key(x, y)].push_back(index);
				for (auto y = Cell(caster.bounds.min.y); y <= Cell(caster.bounds.max.y); ++y)
					for (auto x = Cell(caster.bounds.min.x); x <= Cell(caster.bounds.max.x); ++x)
						worldCells_[Key(x, y)].push_back(index);
			}

			const Level& level_;
			ViewBasis basis_;
			std::vector<Caster> casters_;
			/// By cell across the sun's view
			std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> cells_;
			/// By cell of the world, across x and y
			std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> worldCells_;
		};

		template <class Map>
		void DrawCaster(const Level& level, const Caster& caster, const CasterShapeFn& shapes, Map& map)
		{
			switch (caster.kind)
			{
			case CasterKind::Meshes:
			{
				const auto& tile = level.tiles[caster.index];
				auto corner = level.Corner(tile);
				for (std::uint32_t m = 0; m < tile.meshCount; ++m)
				{
					const auto& mesh = level.meshes[tile.meshFirst + m];
					if (!BlocksLight(level, mesh))
						continue;
					auto point = [&](std::uint32_t i) {
						const auto& p = level.vertices[mesh.vertexFirst + level.indices[mesh.indexFirst + i]].position;
						return corner + math::Vector3d{p[0], p[1], p[2]};
					};
					for (std::uint32_t i = 0; i + 2 < mesh.indexCount; i += 3)
						map.Triangle(point(i), point(i + 1), point(i + 2));
				}
				break;
			}
			case CasterKind::Column:
			{
				const auto& column = level.columns[caster.index];
				auto last = level.world.samplesPerColumn - 1;
				for (std::uint32_t j = 0; j < last; ++j)
				{
					for (std::uint32_t i = 0; i < last; ++i)
					{
						if (level.IsHole(column, i, j))
							continue;
						auto p00 = level.SamplePoint(column, i, j), p10 = level.SamplePoint(column, i + 1, j);
						auto p11 = level.SamplePoint(column, i + 1, j + 1), p01 = level.SamplePoint(column, i, j + 1);
						map.Triangle(p00, p10, p11);
						map.Triangle(p00, p11, p01);
					}
				}
				break;
			}
			case CasterKind::Instances:
			{
				const auto& tile = level.tiles[caster.index];
				for (std::uint32_t i = 0; i < tile.instanceCount; ++i)
				{
					const auto& instance = level.instances[tile.instanceFirst + i];
					if (!(instance.flags & gmxmap::InstanceCastsShadows))
						continue;
					const auto* triangles = shapes ? shapes(instance.model) : nullptr;
					if (!triangles)
						continue;
					auto rows = InstanceMatrix(instance);
					math::Vector3d origin{instance.origin[0], instance.origin[1], instance.origin[2]};
					auto place = [&](const math::Vector3f& p) {
						math::Vector3d local(p);
						return origin + math::Vector3d{math::Dot(rows[0], local), math::Dot(rows[1], local), math::Dot(rows[2], local)};
					};
					for (std::size_t k = 0; k + 2 < triangles->size(); k += 3)
						map.Triangle(place((*triangles)[k]), place((*triangles)[k + 1]), place((*triangles)[k + 2]));
				}
				break;
			}
			}
		}

		/// A depth map around a lit area, at texel units (coarser if the area is too large), with all that casts into it
		DepthMap MapAround(const Level& level, const Casters& casters, const ViewBasis& basis, const CasterShapeFn& shapes,
			const partition::Bounds& lit, double texel)
		{
			auto area = Footprint::Of(basis, lit);
			double reach = std::max(area.u1 - area.u0, area.v1 - area.v0);
			texel = std::max(texel, reach / (MaxDepthTexels - 2 * (Soften + 2)));
			double margin = texel * (Soften + 2);
			area.u0 -= margin;
			area.v0 -= margin;
			area.u1 += margin;
			area.v1 += margin;
			// anything nearer the sun than the area's far side can shade it
			DepthMap map(basis, area, texel);
			casters.ForEachInto(area, [&](const Caster& caster) { DrawCaster(level, caster, shapes, map); });
			return map;
		}

		/// A depth map toward each of the sky's directions around a lit area, with what's within SkyReach of it, at texel units
		/// (coarser if the area is too large)
		std::vector<DepthMap> SkyMapsAround(const Level& level, const Casters& casters, const CasterShapeFn& shapes, const partition::Bounds& lit,
			double texel = SkyTexel)
		{
			partition::Bounds reach{{lit.min.x - SkyReach, lit.min.y - SkyReach, lit.min.z}, {lit.max.x + SkyReach, lit.max.y + SkyReach, lit.max.z}};
			auto near = casters.Near(reach);
			std::vector<DepthMap> maps;
			maps.reserve(SkyDirectionCount);
			for (const auto& direction : SkyDirections())
			{
				auto basis = BasisAlong(-direction);
				auto area = Footprint::Of(basis, lit);
				double spacing = std::max(texel, std::max(area.u1 - area.u0, area.v1 - area.v0) / (MaxDepthTexels - 4));
				area.u0 -= 2.0 * spacing;
				area.v0 -= 2.0 * spacing;
				area.u1 += 2.0 * spacing;
				area.v1 += 2.0 * spacing;
				auto& map = maps.emplace_back(basis, area, spacing);
				for (const auto* caster : near)
				{
					auto footprint = Footprint::Of(basis, caster->bounds);
					if (footprint.Overlaps(area) && footprint.near <= area.far)
						DrawCaster(level, *caster, shapes, map);
				}
			}
			return maps;
		}

		/// How much of the sky a point sees, 0 to 1, each direction weighed by how much the surface faces it
		double SkyVisible(const std::vector<DepthMap>& maps, const math::Vector3d& point, const math::Vector3d& normal)
		{
			const auto& directions = SkyDirections();
			double facing = 0.0, seen = 0.0;
			for (std::size_t k = 0; k < maps.size(); ++k)
			{
				double weight = math::Dot(normal, directions[k]);
				if (weight <= 0.0)
					continue;
				facing += weight;
				seen += weight * maps[k].SurfaceVisible(point, normal, 0);
			}
			return facing > 0.0 ? seen / facing : 0.0;
		}

		/// What a lamp sees: a cube of six depth maps around it, each texel the nearest depth along its face's axis
		class LampMap
		{
		public:
			LampMap(const math::Vector3d& origin, double reach) : origin_(origin)
			{
				size_ = std::clamp(static_cast<int>(reach / LampTexelAtReach), MinLampTexels, MaxLampTexels);
				for (auto& face : faces_)
					face.assign(static_cast<std::size_t>(size_) * size_, std::numeric_limits<float>::infinity());
			}

			void Triangle(const math::Vector3d& a, const math::Vector3d& b, const math::Vector3d& c)
			{
				const std::array<math::Vector3d, 3> local{a - origin_, b - origin_, c - origin_};
				for (int face = 0; face < 6; ++face)
					DrawOnFace(face, local);
			}

			/// How much of the lamp a point sees, 0 to 1, the soft edge's share of texels around it
			double Visible(const math::Vector3d& point, const math::Vector3d& normal) const
			{
				auto local = point - origin_;
				int face = FaceOf(local);
				auto [u, v, depth] = OnFace(face, local);
				if (!(depth > 0.0))
					return 1.0;
				double x = (u + 1.0) * 0.5 * size_, y = (v + 1.0) * 0.5 * size_;
				// a texel's width where the point is, against the surface's slope to the lamp
				double texel = 2.0 * depth / size_;
				double facing = std::max(-math::Dot(normal, math::Normalized(local)), 0.05);
				double tangent = std::min(std::sqrt(std::max(0.0, 1.0 - facing * facing)) / facing, 10.0);
				double compared = depth - (texel * (1.5 + 2.0 * tangent) + 1.0);
				const auto& texels = faces_[static_cast<std::size_t>(face)];
				int cx = static_cast<int>(std::floor(x)), cy = static_cast<int>(std::floor(y));
				int lit = 0, total = 0;
				for (int dy = -Soften; dy <= Soften; ++dy)
				{
					for (int dx = -Soften; dx <= Soften; ++dx)
					{
						int px = cx + dx, py = cy + dy;
						++total;
						if (px < 0 || py < 0 || px >= size_ || py >= size_ || compared <= texels[static_cast<std::size_t>(py) * size_ + px])
							++lit;
					}
				}
				return static_cast<double>(lit) / total;
			}

		private:
			struct Projected
			{
				double u, v, depth;
			};

			/// The face a direction from the lamp goes through: +x, -x, +y, -y, +z, -z
			static int FaceOf(const math::Vector3d& local)
			{
				double ax = std::abs(local.x), ay = std::abs(local.y), az = std::abs(local.z);
				if (ax >= ay && ax >= az)
					return local.x >= 0.0 ? 0 : 1;
				if (ay >= az)
					return local.y >= 0.0 ? 2 : 3;
				return local.z >= 0.0 ? 4 : 5;
			}

			/// A point in a face's frame: across it, and its depth along the face's axis
			static Projected OnFace(int face, const math::Vector3d& local)
			{
				int axis = face / 2;
				double sign = face % 2 ? -1.0 : 1.0;
				double depth = sign * local[static_cast<std::size_t>(axis)];
				double a = local[static_cast<std::size_t>((axis + 1) % 3)], b = local[static_cast<std::size_t>((axis + 2) % 3)];
				return {a / depth, b / depth, depth};
			}

			void DrawOnFace(int face, const std::array<math::Vector3d, 3>& local)
			{
				int axis = face / 2;
				double sign = face % 2 ? -1.0 : 1.0;
				auto depthOf = [&](const math::Vector3d& p) { return sign * p[static_cast<std::size_t>(axis)]; };
				// the triangle cut to what's in front of the face
				std::array<math::Vector3d, 4> kept;
				int count = 0;
				for (int i = 0; i < 3; ++i)
				{
					const auto& p = local[static_cast<std::size_t>(i)];
					const auto& q = local[static_cast<std::size_t>((i + 1) % 3)];
					double dp = depthOf(p) - LampNear, dq = depthOf(q) - LampNear;
					if (dp >= 0.0)
						kept[static_cast<std::size_t>(count++)] = p;
					if ((dp >= 0.0) != (dq >= 0.0))
						kept[static_cast<std::size_t>(count++)] = p + (q - p) * (dp / (dp - dq));
				}
				for (int i = 1; i + 1 < count; ++i)
					DrawProjected(face, OnFace(face, kept[0]), OnFace(face, kept[static_cast<std::size_t>(i)]),
						OnFace(face, kept[static_cast<std::size_t>(i + 1)]));
			}

			/// The inverse depth goes straight across a face: it's what's interpolated
			void DrawProjected(int face, const Projected& a, const Projected& b, const Projected& c)
			{
				double half = 0.5 * size_;
				double x[3] = {(a.u + 1.0) * half, (b.u + 1.0) * half, (c.u + 1.0) * half};
				double y[3] = {(a.v + 1.0) * half, (b.v + 1.0) * half, (c.v + 1.0) * half};
				double w[3] = {1.0 / a.depth, 1.0 / b.depth, 1.0 / c.depth};
				double area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
				if (std::abs(area) < 1e-12)
					return;
				int minX = std::max(0, static_cast<int>(std::floor(std::min({x[0], x[1], x[2]}))));
				int maxX = std::min(size_ - 1, static_cast<int>(std::floor(std::max({x[0], x[1], x[2]}))));
				int minY = std::max(0, static_cast<int>(std::floor(std::min({y[0], y[1], y[2]}))));
				int maxY = std::min(size_ - 1, static_cast<int>(std::floor(std::max({y[0], y[1], y[2]}))));
				auto& texels = faces_[static_cast<std::size_t>(face)];
				for (int py = minY; py <= maxY; ++py)
				{
					for (int px = minX; px <= maxX; ++px)
					{
						double cx = px + 0.5, cy = py + 0.5;
						double w0 = ((x[1] - cx) * (y[2] - cy) - (x[2] - cx) * (y[1] - cy)) / area;
						double w1 = ((x[2] - cx) * (y[0] - cy) - (x[0] - cx) * (y[2] - cy)) / area;
						double w2 = 1.0 - w0 - w1;
						if (w0 < 0.0 || w1 < 0.0 || w2 < 0.0)
							continue;
						double inverse = w0 * w[0] + w1 * w[1] + w2 * w[2];
						if (!(inverse > 0.0))
							continue;
						auto& at = texels[static_cast<std::size_t>(py) * size_ + px];
						at = std::min(at, static_cast<float>(1.0 / inverse));
					}
				}
			}

			math::Vector3d origin_;
			int size_ = 0;
			std::array<std::vector<float>, 6> faces_;
		};

		/// A lamp, how far it lights, and its shadows
		struct LitLamp
		{
			world::Lamp lamp;
			double reach = 0.0;
			partition::Bounds bounds;
			std::unique_ptr<LampMap> map;
		};

		/// Those whose light reaches into a box
		std::vector<const LitLamp*> LampsInto(const std::vector<LitLamp>& lamps, const partition::Bounds& box)
		{
			std::vector<const LitLamp*> found;
			for (const auto& lamp : lamps)
			{
				if (partition::Overlaps(lamp.bounds, box))
					found.push_back(&lamp);
			}
			return found;
		}

		/// A texel's light, and the part of it that bounces
		struct TexelLight
		{
			math::Vector3d all;
			math::Vector3d bouncing;
		};

		/// The lamps' light on a point as a texel holds it: GatherSampleStandardLightSSE's falloff and facing, and as much of
		/// each as the point sees
		TexelLight LampLight(const std::vector<const LitLamp*>& lamps, const math::Vector3d& point, const math::Vector3d& normal)
		{
			TexelLight light;
			for (const auto* lit : lamps)
			{
				auto delta = lit->lamp.origin - point;
				double distance = math::Length(delta);
				if (!(distance > 0.0) || distance > lit->reach)
					continue;
				auto toLamp = delta / distance;
				double facing = math::Dot(normal, toLamp);
				if (facing <= 0.0)
					continue;
				double falloff = world::LampFalloff(lit->lamp, distance, toLamp);
				if (falloff <= 0.0)
					continue;
				double visible = lit->map ? lit->map->Visible(point, normal) : 1.0;
				auto lamp = lit->lamp.intensity * (falloff * facing * visible / 255.0);
				light.all += lamp;
				if (lit->lamp.bounces)
					light.bouncing += lamp;
			}
			return light;
		}

		/// The sun, the sky and the lamps on a point
		TexelLight LightOn(const world::SkyLight& sky, const std::vector<const LitLamp*>& lamps, const math::Vector3d& point,
			const math::Vector3d& normal, double sunVisible, double skyVisible)
		{
			auto light = LampLight(lamps, point, normal);
			math::Vector3d sun(SurfaceLight(sky, normal, sunVisible, 0.0)), skyLight(SurfaceLight(sky, normal, 0.0, skyVisible));
			light.all += sun + skyLight;
			light.bouncing += skyLight;
			if (sky.sunBounces)
				light.bouncing += sun;
			return light;
		}

		void Store(LightTexture& texture, std::size_t at, const TexelLight& light)
		{
			texture.texels[at] = light.all.ToFloat();
			if (!texture.bouncing.empty())
				texture.bouncing[at] = light.bouncing.ToFloat();
		}

		math::Vector3d GroundNormal(const Level& level, double x, double y, double h)
		{
			auto at = [&](double px, double py) { return level.GroundHeight(px, py).value_or(h); };
			double step = GroundTexel * 0.5;
			double dx = (at(x + step, y) - at(x - step, y)) / (2.0 * step);
			double dy = (at(x, y + step) - at(x, y - step)) / (2.0 * step);
			return math::Normalized(math::Vector3d{-dx, -dy, 1.0});
		}

		/// A texture of that size, with room for the part that bounces when split
		LightTexture Unlit(int width, int height, bool split)
		{
			LightTexture texture{width, height, std::vector<math::Vector3f>(static_cast<std::size_t>(width) * height)};
			if (split)
				texture.bouncing.resize(texture.texels.size());
			return texture;
		}

		LightTexture LightColumn(const Level& level, const Casters& casters, const ViewBasis& basis, const world::SkyLight& sky,
			const CasterShapeFn& shapes, const std::vector<LitLamp>& allLamps, const Column& column, bool sunLit, bool split)
		{
			const auto& world = level.world;
			bool submerged = Submerged(level, column, SubmergedDepth);
			double spacing = submerged ? world.heightSpacing : GroundTexel;
			int n = static_cast<int>(std::lround(world.tileSize / spacing)) + 1;
			auto texture = Unlit(n, n, split);
			std::optional<DepthMap> map;
			if (sunLit && !submerged)
				map.emplace(MapAround(level, casters, basis, shapes, ColumnBounds(level, column), GroundTexel * 0.5));
			std::vector<DepthMap> skyMaps;
			if (!submerged)
				skyMaps = SkyMapsAround(level, casters, shapes, ColumnBounds(level, column));
			auto lamps = LampsInto(allLamps, ColumnBounds(level, column));
			double cornerX = column.record.index[0] * world.tileSize, cornerY = column.record.index[1] * world.tileSize;
			auto edge = static_cast<std::uint32_t>(world.samplesPerColumn - 1);
			auto pointAt = [&](int i, int j, math::Vector3d& normal) {
				double x = cornerX + i * spacing, y = cornerY + j * spacing;
				// the sample nearest, for where the ground has a hole
				auto si = static_cast<std::uint32_t>(std::min<double>(std::lround(i * spacing / world.heightSpacing), edge));
				auto sj = static_cast<std::uint32_t>(std::min<double>(std::lround(j * spacing / world.heightSpacing), edge));
				double h = level.GroundHeight(x, y).value_or(level.SampleHeight(column, si, sj));
				normal = GroundNormal(level, x, y, h);
				return math::Vector3d{x, y, h};
			};

			// the sky every SkyStep texels and on the far edges, between them from the four around
			int steps = (n - 1 + SkyStep - 1) / SkyStep;
			int coarse = steps + 1;
			std::vector<double> skyAt(static_cast<std::size_t>(coarse) * coarse, 1.0);
			if (!skyMaps.empty())
			{
				for (int b = 0; b < coarse; ++b)
				{
					for (int a = 0; a < coarse; ++a)
					{
						math::Vector3d normal;
						auto point = pointAt(std::min(a * SkyStep, n - 1), std::min(b * SkyStep, n - 1), normal);
						skyAt[static_cast<std::size_t>(b) * coarse + a] = SkyVisible(skyMaps, point, normal);
					}
				}
			}
			auto skyBetween = [&](int i, int j) {
				auto place = [&](int t, int& at, double& f) {
					at = std::min(t / SkyStep, steps - 1);
					int from = at * SkyStep, to = std::min((at + 1) * SkyStep, n - 1);
					f = to > from ? static_cast<double>(t - from) / (to - from) : 0.0;
				};
				if (steps == 0)
					return skyAt[0];
				int a = 0, b = 0;
				double fa = 0.0, fb = 0.0;
				place(i, a, fa);
				place(j, b, fb);
				auto at = [&](int x, int y) { return skyAt[static_cast<std::size_t>(y) * coarse + x]; };
				double bottom = at(a, b) * (1.0 - fa) + at(a + 1, b) * fa;
				double top = at(a, b + 1) * (1.0 - fa) + at(a + 1, b + 1) * fa;
				return bottom * (1.0 - fb) + top * fb;
			};

			for (int j = 0; j < n; ++j)
			{
				for (int i = 0; i < n; ++i)
				{
					math::Vector3d normal;
					auto point = pointAt(i, j, normal);
					double visible = map ? map->SurfaceVisible(point, normal) : (submerged ? 1.0 : 0.0);
					Store(texture, static_cast<std::size_t>(j) * n + i, LightOn(sky, lamps, point, normal, visible, skyBetween(i, j)));
				}
			}
			return texture;
		}

		/// Unlit texels take their lit neighbours' light, so bilinear filtering past a face's edge finds light
		void Dilate(LightTexture& texture, std::vector<bool>& covered)
		{
			for (int pass = 0; pass < 2; ++pass)
			{
				auto next = covered;
				for (int y = 0; y < texture.height; ++y)
				{
					for (int x = 0; x < texture.width; ++x)
					{
						auto at = static_cast<std::size_t>(y) * texture.width + x;
						if (covered[at])
							continue;
						math::Vector3d sum{}, bouncing{};
						int count = 0;
						for (int dy = -1; dy <= 1; ++dy)
						{
							for (int dx = -1; dx <= 1; ++dx)
							{
								int nx = x + dx, ny = y + dy;
								if (nx < 0 || ny < 0 || nx >= texture.width || ny >= texture.height)
									continue;
								auto from = static_cast<std::size_t>(ny) * texture.width + nx;
								if (!covered[from])
									continue;
								sum += math::Vector3d(texture.texels[from]);
								if (!texture.bouncing.empty())
									bouncing += math::Vector3d(texture.bouncing[from]);
								++count;
							}
						}
						if (count)
						{
							texture.texels[at] = (sum / count).ToFloat();
							if (!texture.bouncing.empty())
								texture.bouncing[at] = (bouncing / count).ToFloat();
							next[at] = true;
						}
					}
				}
				covered = std::move(next);
			}
		}

		LightTexture LightChart(const Level& level, const world::SkyLight& sky, const DepthMap* map,
			const std::vector<DepthMap>& skyMaps, const std::vector<const LitLamp*>& lamps, const gmxmap::Mesh& mesh,
			const math::Vector3d& corner, bool split)
		{
			auto texture = Unlit(mesh.chartWidth, mesh.chartHeight, split);
			std::vector<bool> covered(texture.texels.size());
			for (std::uint32_t t = 0; t + 2 < mesh.indexCount; t += 3)
			{
				const gmxmap::Vertex* v[3];
				for (int k = 0; k < 3; ++k)
					v[k] = &level.vertices[mesh.vertexFirst + level.indices[mesh.indexFirst + t + k]];
				float nx = 0, ny = 0, nz = 0;
				gmxmap::UnpackNormal(v[0]->normal, nx, ny, nz);
				auto normal = math::Normalized(math::Vector3d{nx, ny, nz});
				double x0 = v[0]->luxel[0], y0 = v[0]->luxel[1], x1 = v[1]->luxel[0], y1 = v[1]->luxel[1], x2 = v[2]->luxel[0], y2 = v[2]->luxel[1];
				double area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
				if (std::abs(area) < 1e-9)
					continue;
				// in luxels, from each corner to the side across from it
				auto side = [](double ax, double ay, double bx, double by) { return std::sqrt((bx - ax) * (bx - ax) + (by - ay) * (by - ay)); };
				std::array<double, 3> heights{std::abs(area) / std::max(side(x1, y1, x2, y2), 1e-9), std::abs(area) / std::max(side(x2, y2, x0, y0), 1e-9),
					std::abs(area) / std::max(side(x0, y0, x1, y1), 1e-9)};
				auto position = [&](int k) { return corner + math::Vector3d{v[k]->position[0], v[k]->position[1], v[k]->position[2]}; };
				std::array<math::Vector3d, 3> p{position(0), position(1), position(2)};
				int minX = std::max(0, static_cast<int>(std::floor(std::min({x0, x1, x2}) - 0.5)));
				int maxX = std::min(texture.width - 1, static_cast<int>(std::floor(std::max({x0, x1, x2}))));
				int minY = std::max(0, static_cast<int>(std::floor(std::min({y0, y1, y2}) - 0.5)));
				int maxY = std::min(texture.height - 1, static_cast<int>(std::floor(std::max({y0, y1, y2}))));
				for (int py = minY; py <= maxY; ++py)
				{
					for (int px = minX; px <= maxX; ++px)
					{
						double cx = px + 0.5, cy = py + 0.5;
						double w0 = ((x1 - cx) * (y2 - cy) - (x2 - cx) * (y1 - cy)) / area;
						double w1 = ((x2 - cx) * (y0 - cy) - (x0 - cx) * (y2 - cy)) / area;
						double w2 = 1.0 - w0 - w1;
						// a luxel half outside still belongs to the face: its edge luxels are filtered from
						constexpr double Slack = -0.25;
						if (w0 < Slack || w1 < Slack || w2 < Slack)
							continue;
						auto at = static_cast<std::size_t>(py) * texture.width + px;
						bool inside = w0 >= 0.0 && w1 >= 0.0 && w2 >= 0.0;
						if (covered[at] && !inside)
							continue;
						w0 = std::max(w0, 0.0);
						w1 = std::max(w1, 0.0);
						w2 = std::max(w2, 0.0);
						double sum = w0 + w1 + w2;
						w0 /= sum;
						w1 /= sum;
						w2 /= sum;
						// a luxel on the face's edge is lit from half a luxel inside it, or the soft edge of a shadow takes in
						// what's past the edge: past a wall's thickness at a room's corner
						double fromEdge = 1e300, middle = 1e300;
						for (auto [w, height] : {std::pair{w0, heights[0]}, {w1, heights[1]}, {w2, heights[2]}})
						{
							fromEdge = std::min(fromEdge, w * height);
							middle = std::min(middle, height / 3.0);
						}
						if (fromEdge < 0.5 && middle > fromEdge)
						{
							double k = std::min((0.5 - fromEdge) / (middle - fromEdge), 1.0);
							w0 += (1.0 / 3.0 - w0) * k;
							w1 += (1.0 / 3.0 - w1) * k;
							w2 += (1.0 / 3.0 - w2) * k;
						}
						auto point = p[0] * w0 + p[1] * w1 + p[2] * w2;
						double visible = map ? map->SurfaceVisible(point, normal) : 0.0;
						double skyVisible = skyMaps.empty() ? 1.0 : SkyVisible(skyMaps, point, normal);
						Store(texture, at, LightOn(sky, lamps, point, normal, visible, skyVisible));
						covered[at] = true;
					}
				}
			}
			Dilate(texture, covered);
			return texture;
		}
	}

	bool BlocksLight(const Level& level, const gmxmap::Mesh& mesh)
	{
		if (mesh.flags & (gmxmap::MeshTranslucent | gmxmap::MeshNoShadow))
			return false;
		const auto& material = level.materials[mesh.material];
		return !(material.flags & (gmxmap::MaterialTranslucent | gmxmap::MaterialWater | gmxmap::MaterialNoDraw));
	}

	bool Submerged(const Level& level, const Column& column, double depth)
	{
		const auto& world = level.world;
		double top = column.record.heightMax * world.heightScale + world.heightOffset;
		double x0 = column.record.index[0] * world.tileSize, y0 = column.record.index[1] * world.tileSize;
		for (const auto& sea : level.seas)
		{
			if (sea.areaMin[0] <= x0 && sea.areaMin[1] <= y0 && sea.areaMax[0] >= x0 + world.tileSize && sea.areaMax[1] >= y0 + world.tileSize &&
				top < sea.surface - depth)
				return true;
		}
		return false;
	}

	math::Vector3f SurfaceLight(const world::SkyLight& sky, const math::Vector3d& normal, double sunVisible, double skyVisible)
	{
		double facing = std::max(0.0, -math::Dot(normal, math::Normalized(sky.direction)));
		// the share of the sky a surface faces, as vrad's hemisphere of sky samples weighs it over open ground
		double skyShare = (1.0 + normal.z) * 0.5;
		return ((sky.sun * (facing * sunVisible) + sky.ambient * (skyShare * skyVisible)) * (1.0 / 255.0)).ToFloat();
	}

	LevelLight LightLevel(const Level& level, const world::SkyLight& sky, std::span<const world::Lamp> lampList, const CasterShapeFn& shapes,
		int threads)
	{
		LevelLight light;
		light.columns.resize(level.columns.size());
		light.meshes.resize(level.meshes.size());
		auto basis = BasisAlong(sky.direction);
		bool sunLit = math::LengthSqr(sky.sun) > 0.0;
		bool split = (sunLit && !sky.sunBounces) || std::any_of(lampList.begin(), lampList.end(), [](const auto& lamp) { return !lamp.bounces; });
		Casters casters(level, basis);

		// the lamps' shadows first, each lamp's on a core of its own
		std::vector<LitLamp> lamps(lampList.size());
		{
			std::atomic<std::size_t> nextLamp = 0;
			auto shade = [&] {
				for (std::size_t i; (i = nextLamp++) < lamps.size();)
				{
					auto& lit = lamps[i];
					lit.lamp = lampList[i];
					lit.reach = world::LampReach(lit.lamp, LampLimit);
					math::Vector3d reach{lit.reach, lit.reach, lit.reach};
					lit.bounds = {lit.lamp.origin - reach, lit.lamp.origin + reach};
					lit.map = std::make_unique<LampMap>(lit.lamp.origin, lit.reach);
					for (const auto* caster : casters.Near(lit.bounds))
					{
						if (caster->bounds.min.z <= lit.bounds.max.z)
							DrawCaster(level, *caster, shapes, *lit.map);
					}
				}
			};
			std::vector<std::thread> shaders;
			for (int t = 1; t < std::min<int>(std::max(threads, 1), static_cast<int>(lamps.size())); ++t)
				shaders.emplace_back(shade);
			shade();
			for (auto& shader : shaders)
				shader.join();
		}

		// a unit of work: a column, or a tile's meshes
		std::vector<std::pair<bool, std::uint32_t>> work;
		for (std::uint32_t c = 0; c < level.columns.size(); ++c)
			work.emplace_back(true, c);
		for (std::uint32_t t = 0; t < level.tiles.size(); ++t)
		{
			const auto& tile = level.tiles[t];
			for (std::uint32_t m = 0; m < tile.meshCount; ++m)
			{
				if (level.meshes[tile.meshFirst + m].chartWidth)
				{
					work.emplace_back(false, t);
					break;
				}
			}
		}
		std::atomic<std::size_t> next = 0;
		auto run = [&] {
			for (std::size_t i; (i = next++) < work.size();)
			{
				auto [isColumn, index] = work[i];
				if (isColumn)
				{
					light.columns[index] = LightColumn(level, casters, basis, sky, shapes, lamps, level.columns[index], sunLit, split);
					continue;
				}
				const auto& tile = level.tiles[index];
				auto corner = level.Corner(tile);
				double finest = 1e300;
				for (std::uint32_t m = 0; m < tile.meshCount; ++m)
				{
					const auto& mesh = level.meshes[tile.meshFirst + m];
					if (mesh.chartWidth && mesh.luxelSize > 0.0f)
						finest = std::min(finest, static_cast<double>(mesh.luxelSize));
				}
				std::optional<DepthMap> map;
				if (sunLit)
					map.emplace(MapAround(level, casters, basis, shapes, level.BoundsOf(tile), std::min(finest, GroundTexel)));
				auto skyMaps = SkyMapsAround(level, casters, shapes, level.BoundsOf(tile), std::clamp(2.0 * finest, MeshSkyTexel, SkyTexel));
				auto tileLamps = LampsInto(lamps, level.BoundsOf(tile));
				for (std::uint32_t m = 0; m < tile.meshCount; ++m)
				{
					const auto& mesh = level.meshes[tile.meshFirst + m];
					if (mesh.chartWidth && mesh.chartHeight)
						light.meshes[tile.meshFirst + m] = LightChart(level, sky, map ? &*map : nullptr, skyMaps, tileLamps, mesh, corner, split);
				}
			}
		};
		std::vector<std::thread> workers;
		for (int t = 1; t < std::max(threads, 1); ++t)
			workers.emplace_back(run);
		run();
		for (auto& worker : workers)
			worker.join();
		AddBouncedLight(level, light, threads);
		for (auto* textures : {&light.columns, &light.meshes})
		{
			for (auto& texture : *textures)
				texture.bouncing = {};
		}
		return light;
	}

	world::LightCube AmbientCubeOf(const world::SkyLight& sky, const std::array<double, 5>& skyVisible, double sunVisible)
	{
		auto above = sky.ambient * (1.0 / 255.0);
		double sunFacingUp = std::max(0.0, -math::Normalized(sky.direction).z);
		auto below = (sky.sun * (sunFacingUp * sunVisible) + sky.ambient * skyVisible[4]) * (GroundReflectivity / 255.0);
		world::LightCube cube;
		for (std::size_t side = 0; side < 4; ++side)
			cube.faces[side] = ((above * skyVisible[side] + below) * 0.5).ToFloat();
		cube.faces[4] = (above * skyVisible[4]).ToFloat();
		cube.faces[5] = below.ToFloat();
		return cube;
	}

	std::vector<world::LightCube> AmbientCubes(const Level& level, const world::SkyLight& sky, const CasterShapeFn& shapes,
		std::span<const math::Vector3d> points, int threads)
	{
		std::vector<world::LightCube> cubes(points.size());
		if (points.empty())
			return cubes;
		auto basis = BasisAlong(sky.direction);
		bool sunLit = math::LengthSqr(sky.sun) > 0.0;
		Casters casters(level, basis);

		// the points by tile across x and y, each tile's lit together
		std::unordered_map<std::uint64_t, std::vector<std::size_t>> byTile;
		for (std::size_t i = 0; i < points.size(); ++i)
		{
			auto x = static_cast<std::uint32_t>(level.TileIndexOf(points[i].x));
			auto y = static_cast<std::uint32_t>(level.TileIndexOf(points[i].y));
			byTile[(static_cast<std::uint64_t>(x) << 32) | y].push_back(i);
		}
		std::vector<const std::vector<std::size_t>*> work;
		for (const auto& [key, indices] : byTile)
			work.push_back(&indices);

		const std::array<math::Vector3d, 5> faces{math::Vector3d{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}};
		std::atomic<std::size_t> next = 0;
		auto run = [&] {
			for (std::size_t w; (w = next++) < work.size();)
			{
				const auto& indices = *work[w];
				partition::Bounds lit{{1e300, 1e300, 1e300}, {-1e300, -1e300, -1e300}};
				for (auto i : indices)
				{
					for (std::size_t axis = 0; axis < 3; ++axis)
					{
						lit.min[axis] = std::min(lit.min[axis], points[i][axis] - 16.0);
						lit.max[axis] = std::max(lit.max[axis], points[i][axis] + 16.0);
					}
				}
				auto skyMaps = SkyMapsAround(level, casters, shapes, lit);
				std::optional<DepthMap> sunMap;
				if (sunLit)
					sunMap.emplace(MapAround(level, casters, basis, shapes, lit, GroundTexel * 0.5));
				for (auto i : indices)
				{
					const auto& point = points[i];
					double sunVisible = sunMap ? sunMap->Visible(point, sunMap->Texel() * 1.5 + 1.0) : 0.0;
					std::array<double, 5> skyVisible{};
					for (std::size_t f = 0; f < faces.size(); ++f)
						skyVisible[f] = SkyVisible(skyMaps, point, faces[f]);
					cubes[i] = AmbientCubeOf(sky, skyVisible, sunVisible);
				}
			}
		};
		std::vector<std::thread> workers;
		for (int t = 1; t < std::max(threads, 1); ++t)
			workers.emplace_back(run);
		run();
		for (auto& worker : workers)
			worker.join();
		return cubes;
	}
}
