#include "gmx/level/level_bounce.h"

#include "gmx/level/view_basis.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace gmx::level
{
	namespace
	{
		/// Directions the lines run in, spread over the whole sphere. A surface looks along each one way or the other
		constexpr int LineDirections = 64;
		/// About how many of the lines that meet a texel it keeps the sightings of
		constexpr double SightingsPerTexel = 32.0;
		/// Lines are as far apart as the finest luxel, within these
		constexpr double MinLineSpacing = 16.0;
		constexpr double MaxLineSpacing = 64.0;
		/// A bundle has at most this many lines across, further apart past it
		constexpr double MaxLinesAcross = 32768.0;
		/// The ground takes part this far around the meshes' tiles
		constexpr double GroundReach = 1024.0;
		/// Hits on a line this close, facing the same way, are one surface: triangles sharing an edge both take a line
		/// through it
		constexpr float SameSurface = 0.5f;
		/// A sighting of nothing: the line left the map
		constexpr std::uint32_t Open = std::numeric_limits<std::uint32_t>::max();
		/// A sighting of the back of a face, as from inside something solid. No light either
		constexpr std::uint32_t Back = Open - 1;
		/// Models' grid points are this far apart, further when there'd be more than MaxProbes
		constexpr double ProbeSpacing = 256.0;
		constexpr std::size_t MaxProbes = 1 << 18;
		/// A grid point seeing more backs of faces than this share of its sightings is inside something solid
		constexpr double SolidShare = 0.25;

		/// A triangle of a surface that takes part: its corners in the world and in its light texture (texel k's centre at
		/// k + 0.5), and which way it faces
		struct Facet
		{
			std::array<math::Vector3d, 3> corners;
			std::array<std::array<double, 2>, 3> texel;
			math::Vector3d normal;
			/// Its texture's first texel's number
			std::uint32_t first = 0;
			int width = 0;
			int height = 0;
			/// World units on a side of its texture's texels
			double texelSize = 0.0;
		};

		/// A light texture that takes part, its texels numbered from first
		struct Part
		{
			LightTexture* texture = nullptr;
			std::uint32_t first = 0;
			math::Vector3d reflectivity;
		};

		struct Surfaces
		{
			std::vector<Part> parts;
			std::vector<Facet> facets;
			std::uint32_t texels = 0;
			double finest = std::numeric_limits<double>::infinity();
			/// The meshes' tiles
			partition::Bounds meshes{{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity(),
				std::numeric_limits<double>::infinity()}, {-std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
				-std::numeric_limits<double>::infinity()}};

			/// Its first texel's number
			std::uint32_t Add(LightTexture& texture, const math::Vector3d& reflectivity)
			{
				parts.push_back({&texture, texels, reflectivity});
				texels += static_cast<std::uint32_t>(texture.texels.size());
				return parts.back().first;
			}

			void Add(Facet facet, const math::Vector3d& facing)
			{
				auto normal = math::Cross(facet.corners[1] - facet.corners[0], facet.corners[2] - facet.corners[0]);
				double length = math::Length(normal);
				if (!(length > 0.0))
					return;
				facet.normal = normal / length;
				if (math::Dot(facet.normal, facing) < 0.0)
					facet.normal = -facet.normal;
				finest = std::min(finest, facet.texelSize);
				facets.push_back(facet);
			}
		};

		math::Vector3d ReflectivityOf(const Level& level, std::uint32_t material)
		{
			if (material >= level.materials.size())
				return {};
			const auto& reflectivity = level.materials[material].reflectivity;
			return {reflectivity[0], reflectivity[1], reflectivity[2]};
		}

		void AddMeshes(const Level& level, LevelLight& light, Surfaces& surfaces, partition::Bounds& around)
		{
			for (const auto& tile : level.tiles)
			{
				auto corner = level.Corner(tile);
				bool any = false;
				for (std::uint32_t m = 0; m < tile.meshCount; ++m)
				{
					auto meshIndex = tile.meshFirst + m;
					const auto& mesh = level.meshes[meshIndex];
					auto& texture = light.meshes[meshIndex];
					if (texture.texels.empty() || !(mesh.luxelSize > 0.0f) || !BlocksLight(level, mesh))
						continue;
					auto first = surfaces.Add(texture, ReflectivityOf(level, mesh.material));
					for (std::uint32_t t = 0; t + 2 < mesh.indexCount; t += 3)
					{
						Facet facet;
						facet.first = first;
						facet.width = texture.width;
						facet.height = texture.height;
						facet.texelSize = mesh.luxelSize;
						math::Vector3d facing{};
						for (int k = 0; k < 3; ++k)
						{
							const auto& v = level.vertices[mesh.vertexFirst + level.indices[mesh.indexFirst + t + k]];
							facet.corners[k] = corner + math::Vector3d{v.position[0], v.position[1], v.position[2]};
							facet.texel[k] = {v.luxel[0], v.luxel[1]};
							float nx = 0, ny = 0, nz = 0;
							gmxmap::UnpackNormal(v.normal, nx, ny, nz);
							facing += math::Vector3d{nx, ny, nz};
						}
						surfaces.Add(facet, facing);
					}
					any = true;
				}
				if (any)
				{
					auto bounds = level.BoundsOf(tile);
					for (std::size_t axis = 0; axis < 3; ++axis)
					{
						around.min[axis] = std::min(around.min[axis], bounds.min[axis]);
						around.max[axis] = std::max(around.max[axis], bounds.max[axis]);
					}
				}
			}
		}

		/// The ground's cells near the meshes, two triangles each as the heightfield splits them
		void AddGround(const Level& level, LevelLight& light, Surfaces& surfaces, const partition::Bounds& around)
		{
			double size = level.TileSize();
			auto last = level.world.samplesPerColumn - 1;
			for (std::size_t c = 0; c < level.columns.size(); ++c)
			{
				const auto& column = level.columns[c];
				double x0 = column.record.index[0] * size, y0 = column.record.index[1] * size;
				if (x0 > around.max.x + GroundReach || x0 + size < around.min.x - GroundReach || y0 > around.max.y + GroundReach ||
					y0 + size < around.min.y - GroundReach)
					continue;
				auto& texture = light.columns[c];
				if (texture.width < 2 || texture.texels.empty())
					continue;
				auto first = surfaces.Add(texture, ReflectivityOf(level, column.record.material));
				double spacing = size / (texture.width - 1);
				auto texelAt = [&](const math::Vector3d& p) {
					return std::array<double, 2>{(p.x - x0) / spacing + 0.5, (p.y - y0) / spacing + 0.5};
				};
				double cell = size / last;
				for (std::uint32_t j = 0; j < last; ++j)
				{
					double y = y0 + j * cell;
					if (y + cell < around.min.y - GroundReach || y > around.max.y + GroundReach)
						continue;
					for (std::uint32_t i = 0; i < last; ++i)
					{
						double x = x0 + i * cell;
						if (x + cell < around.min.x - GroundReach || x > around.max.x + GroundReach || level.IsHole(column, i, j))
							continue;
						auto p00 = level.SamplePoint(column, i, j), p10 = level.SamplePoint(column, i + 1, j);
						auto p11 = level.SamplePoint(column, i + 1, j + 1), p01 = level.SamplePoint(column, i, j + 1);
						for (const auto& corners : {std::array{p00, p10, p11}, std::array{p00, p11, p01}})
						{
							Facet facet;
							facet.corners = corners;
							facet.texel = {texelAt(corners[0]), texelAt(corners[1]), texelAt(corners[2])};
							facet.first = first;
							facet.width = texture.width;
							facet.height = texture.height;
							facet.texelSize = spacing;
							surfaces.Add(facet, {0.0, 0.0, 1.0});
						}
					}
				}
			}
		}

		Surfaces SurfacesOf(const Level& level, LevelLight& light)
		{
			Surfaces surfaces;
			AddMeshes(level, light, surfaces, surfaces.meshes);
			if (!surfaces.facets.empty())
				AddGround(level, light, surfaces, surfaces.meshes);
			return surfaces;
		}

		/// 0 to 1, always the same for the same two numbers
		double Hash(std::uint64_t a, std::uint64_t b)
		{
			std::uint64_t x = a * 0x9E3779B97F4A7C15ull ^ (b + 0x632BE59BD9B4E019ull);
			x ^= x >> 30;
			x *= 0xBF58476D1CE4E5B9ull;
			x ^= x >> 27;
			x *= 0x94D049BB133111EBull;
			x ^= x >> 31;
			return static_cast<double>(x >> 11) / 9007199254740992.0;
		}

		/// Spread evenly over the sphere: a golden angle apart around, even steps of height
		const std::array<math::Vector3d, LineDirections>& SphereDirections()
		{
			static const auto directions = [] {
				std::array<math::Vector3d, LineDirections> out;
				const double golden = std::numbers::pi * (3.0 - std::sqrt(5.0));
				for (int k = 0; k < LineDirections; ++k)
				{
					double z = 1.0 - 2.0 * (k + 0.5) / LineDirections;
					double r = std::sqrt(1.0 - z * z);
					out[static_cast<std::size_t>(k)] = {r * std::cos(golden * k), r * std::sin(golden * k), z};
				}
				return out;
			}();
			return directions;
		}

		/// Where a line meets a surface
		struct Hit
		{
			/// The line in the high half, the depth along it in the low: sorted, each line's hits are together and in order
			std::uint64_t key = 0;
			float depth = 0.0f;
			std::uint32_t texel = 0;
			/// Its surface faces along the line
			bool forward = false;
			/// It's one of its texel's sightings
			bool kept = false;
		};

		/// One direction's lines: a grid across it, spacing apart, shifted by part of a spacing so that the bundles don't
		/// line up with each other
		class Bundle
		{
		public:
			Bundle(const Surfaces& surfaces, const math::Vector3d& direction, double spacing, int index)
				: basis_(BasisAlong(direction)), index_(static_cast<std::uint64_t>(index))
			{
				constexpr double Far = std::numeric_limits<double>::infinity();
				double u0 = Far, v0 = Far, u1 = -Far, v1 = -Far;
				nearest_ = Far;
				for (const auto& facet : surfaces.facets)
				{
					for (const auto& p : facet.corners)
					{
						double u = math::Dot(p, basis_.u), v = math::Dot(p, basis_.v);
						u0 = std::min(u0, u);
						v0 = std::min(v0, v);
						u1 = std::max(u1, u);
						v1 = std::max(v1, v);
						nearest_ = std::min(nearest_, math::Dot(p, basis_.along));
					}
				}
				spacing_ = std::max(spacing, std::max(u1 - u0, v1 - v0) / MaxLinesAcross);
				u0_ = u0 - spacing_ * (1.0 + Hash(index_, 1));
				v0_ = v0 - spacing_ * (1.0 + Hash(index_, 2));
				width_ = static_cast<std::uint64_t>(std::ceil((u1 - u0_) / spacing_)) + 1;
				height_ = static_cast<std::uint64_t>(std::ceil((v1 - v0_) / spacing_)) + 1;
			}

			/// The line nearest point, and point's depth along it. False off the bundle
			bool LineAt(const math::Vector3d& point, std::uint64_t& line, float& depth) const
			{
				double x = (math::Dot(point, basis_.u) - u0_) / spacing_;
				double y = (math::Dot(point, basis_.v) - v0_) / spacing_;
				if (x < 0.0 || y < 0.0 || x >= static_cast<double>(width_) || y >= static_cast<double>(height_))
					return false;
				line = static_cast<std::uint64_t>(y) * width_ + static_cast<std::uint64_t>(x);
				depth = static_cast<float>(std::max(0.0, math::Dot(point, basis_.along) - nearest_));
				return true;
			}

			/// The lines through the facet, each a hit
			void Draw(const Facet& facet, std::vector<Hit>& hits) const
			{
				std::array<double, 3> x, y, z;
				for (int k = 0; k < 3; ++k)
				{
					x[k] = (math::Dot(facet.corners[k], basis_.u) - u0_) / spacing_;
					y[k] = (math::Dot(facet.corners[k], basis_.v) - v0_) / spacing_;
					z[k] = math::Dot(facet.corners[k], basis_.along) - nearest_;
				}
				double area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
				if (std::abs(area) < 1e-12)
					return;
				// every texel is to be kept about SightingsPerTexel times over all the bundles
				double met = LineDirections * 0.5 * (facet.texelSize / spacing_) * (facet.texelSize / spacing_);
				double keep = std::min(1.0, SightingsPerTexel / met);
				bool forward = math::Dot(facet.normal, basis_.along) > 0.0;
				auto low = [](double a, double b, double c) { return static_cast<std::int64_t>(std::floor(std::min({a, b, c}))); };
				auto high = [](double a, double b, double c) { return static_cast<std::int64_t>(std::floor(std::max({a, b, c}))); };
				auto minX = std::max<std::int64_t>(0, low(x[0], x[1], x[2]));
				auto maxX = std::min<std::int64_t>(static_cast<std::int64_t>(width_) - 1, high(x[0], x[1], x[2]));
				auto minY = std::max<std::int64_t>(0, low(y[0], y[1], y[2]));
				auto maxY = std::min<std::int64_t>(static_cast<std::int64_t>(height_) - 1, high(y[0], y[1], y[2]));
				for (auto py = minY; py <= maxY; ++py)
				{
					for (auto px = minX; px <= maxX; ++px)
					{
						double cx = px + 0.5, cy = py + 0.5;
						double w0 = ((x[1] - cx) * (y[2] - cy) - (x[2] - cx) * (y[1] - cy)) / area;
						double w1 = ((x[2] - cx) * (y[0] - cy) - (x[0] - cx) * (y[2] - cy)) / area;
						double w2 = 1.0 - w0 - w1;
						if (w0 < 0.0 || w1 < 0.0 || w2 < 0.0)
							continue;
						double tx = w0 * facet.texel[0][0] + w1 * facet.texel[1][0] + w2 * facet.texel[2][0];
						double ty = w0 * facet.texel[0][1] + w1 * facet.texel[1][1] + w2 * facet.texel[2][1];
						auto column = std::clamp(static_cast<int>(std::floor(tx)), 0, facet.width - 1);
						auto row = std::clamp(static_cast<int>(std::floor(ty)), 0, facet.height - 1);
						auto line = static_cast<std::uint64_t>(py) * width_ + static_cast<std::uint64_t>(px);
						auto depth = static_cast<float>(std::max(0.0, w0 * z[0] + w1 * z[1] + w2 * z[2]));
						Hit hit;
						// a float's bits sort as it does when it isn't negative
						hit.key = (line << 32) | std::bit_cast<std::uint32_t>(depth);
						hit.depth = depth;
						hit.texel = facet.first + static_cast<std::uint32_t>(row * facet.width + column);
						hit.forward = forward;
						hit.kept = Hash(line, index_) < keep;
						hits.push_back(hit);
					}
				}
			}

		private:
			ViewBasis basis_;
			std::uint64_t index_ = 0;
			double u0_ = 0.0, v0_ = 0.0, spacing_ = 1.0, nearest_ = 0.0;
			std::uint64_t width_ = 1, height_ = 1;
		};

		using Sighting = std::pair<std::uint32_t, std::uint32_t>;

		/// What the surface hit at i sees on its line, from start to end in it: the next surface the way it faces, if that
		/// faces back, Back if it doesn't, Open past the last
		std::uint32_t Seen(const std::vector<Hit>& hits, std::size_t start, std::size_t end, std::size_t i)
		{
			const auto& hit = hits[i];
			std::ptrdiff_t step = hit.forward ? 1 : -1;
			for (auto j = static_cast<std::ptrdiff_t>(i) + step; j >= static_cast<std::ptrdiff_t>(start) && j < static_cast<std::ptrdiff_t>(end); j += step)
			{
				const auto& other = hits[static_cast<std::size_t>(j)];
				if (other.forward == hit.forward && std::abs(other.depth - hit.depth) < SameSurface)
					continue;
				return other.forward != hit.forward ? other.texel : Back;
			}
			return Open;
		}

		/// Each kept hit's texel, and the texel it sees
		void Sight(std::vector<Hit>& hits, std::vector<Sighting>& sightings)
		{
			std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.key < b.key; });
			for (std::size_t start = 0; start < hits.size();)
			{
				auto line = hits[start].key >> 32;
				auto end = start + 1;
				while (end < hits.size() && (hits[end].key >> 32) == line)
					++end;
				for (auto i = start; i < end; ++i)
				{
					if (hits[i].kept)
						sightings.emplace_back(hits[i].texel, Seen(hits, start, end, i));
				}
				start = end;
			}
		}

		/// What a grid point sees both ways along its line in the bundle, from hits sorted by Sight: seen[0] along the
		/// lines, seen[1] back along them
		void SightFrom(const Bundle& bundle, const std::vector<Hit>& hits, const math::Vector3d& point, std::uint32_t* seen)
		{
			seen[0] = seen[1] = Open;
			std::uint64_t line = 0;
			float depth = 0.0f;
			if (!bundle.LineAt(point, line, depth))
				return;
			auto byKey = [](const Hit& hit, std::uint64_t key) { return hit.key < key; };
			auto start = std::lower_bound(hits.begin(), hits.end(), line << 32, byKey);
			auto end = std::lower_bound(start, hits.end(), (line + 1) << 32, byKey);
			auto next = std::lower_bound(start, end, (line << 32) | std::bit_cast<std::uint32_t>(depth), byKey);
			if (next != end)
				seen[0] = next->forward ? Back : next->texel;
			if (next != start)
			{
				const auto& before = *std::prev(next);
				seen[1] = before.forward ? before.texel : Back;
			}
		}

		/// What each texel sees: texel t's sightings are seen[first[t]] to seen[first[t + 1]]
		struct Sightings
		{
			std::vector<std::uint32_t> first;
			std::vector<std::uint32_t> seen;

			bool Any(std::uint32_t texel) const { return first[texel + 1] > first[texel]; }
		};

		/// Runs fn(begin, end) over parts of 0 to count on threads
		template <class Fn>
		void InParallel(std::size_t count, int threads, Fn&& fn)
		{
			auto parts = static_cast<std::size_t>(std::max(threads, 1));
			auto each = (count + parts - 1) / parts;
			std::vector<std::thread> workers;
			for (std::size_t p = 1; p < parts && p * each < count; ++p)
				workers.emplace_back([&, p] { fn(p * each, std::min(count, (p + 1) * each)); });
			fn(0, std::min(count, each));
			for (auto& worker : workers)
				worker.join();
		}

		/// What the texels see, and what each probe point sees both ways along every bundle: probe p's sightings are
		/// probeSeen[p * 2 * LineDirections] on, two a bundle
		Sightings Look(const Surfaces& surfaces, const std::vector<math::Vector3d>& probes, std::vector<std::uint32_t>& probeSeen, int threads)
		{
			probeSeen.assign(probes.size() * 2 * LineDirections, Open);
			double spacing = std::clamp(surfaces.finest, MinLineSpacing, MaxLineSpacing);
			std::vector<std::vector<Sighting>> found(static_cast<std::size_t>(threads));
			std::atomic<int> next = 0;
			auto work = [&](std::vector<Sighting>& out) {
				std::vector<Hit> hits;
				for (int k; (k = next++) < LineDirections;)
				{
					Bundle bundle(surfaces, SphereDirections()[static_cast<std::size_t>(k)], spacing, k);
					hits.clear();
					for (const auto& facet : surfaces.facets)
						bundle.Draw(facet, hits);
					Sight(hits, out);
					for (std::size_t p = 0; p < probes.size(); ++p)
						SightFrom(bundle, hits, probes[p], &probeSeen[(p * LineDirections + static_cast<std::size_t>(k)) * 2]);
				}
			};
			std::vector<std::thread> workers;
			for (std::size_t t = 1; t < found.size(); ++t)
				workers.emplace_back(work, std::ref(found[t]));
			work(found[0]);
			for (auto& worker : workers)
				worker.join();

			Sightings sightings;
			sightings.first.assign(surfaces.texels + 1, 0);
			for (const auto& list : found)
				for (const auto& [texel, seen] : list)
					++sightings.first[texel + 1];
			for (std::uint32_t t = 0; t < surfaces.texels; ++t)
				sightings.first[t + 1] += sightings.first[t];
			sightings.seen.resize(sightings.first.back());
			auto fill = sightings.first;
			for (const auto& list : found)
				for (const auto& [texel, seen] : list)
					sightings.seen[fill[texel]++] = seen;
			return sightings;
		}

		math::Vector3d Times(const math::Vector3d& a, const math::Vector3d& b)
		{
			return {a.x * b.x, a.y * b.y, a.z * b.z};
		}

		/// What each texel gives off: its light times its reflectivity
		std::vector<math::Vector3d> Given(const Surfaces& surfaces, const std::vector<math::Vector3d>& direct, const std::vector<math::Vector3d>& bounced)
		{
			std::vector<math::Vector3d> given(surfaces.texels);
			for (const auto& part : surfaces.parts)
			{
				auto count = static_cast<std::uint32_t>(part.texture->texels.size());
				for (auto t = part.first; t < part.first + count; ++t)
					given[t] = Times(part.reflectivity, direct[t] + bounced[t]);
			}
			return given;
		}

		/// The light falling on each texel from what it sees: the mean of what the seen texels give off
		std::vector<math::Vector3d> Gather(const Surfaces& surfaces, const Sightings& sightings, const std::vector<math::Vector3d>& direct,
			const std::vector<math::Vector3d>& bounced, int threads)
		{
			auto given = Given(surfaces, direct, bounced);
			std::vector<math::Vector3d> gathered(surfaces.texels);
			InParallel(surfaces.texels, threads, [&](std::size_t begin, std::size_t end) {
				for (auto t = begin; t < end; ++t)
				{
					auto from = sightings.first[t], to = sightings.first[t + 1];
					if (from == to)
						continue;
					math::Vector3d sum{};
					for (auto s = from; s < to; ++s)
					{
						if (sightings.seen[s] < Back)
							sum += given[sightings.seen[s]];
					}
					gathered[t] = sum * (1.0 / (to - from));
				}
			});
			return gathered;
		}

		/// Points over the meshes' tiles and a point past them on every side, ProbeSpacing apart, or further when there'd be
		/// more than MaxProbes
		BounceProbes ProbeGrid(const partition::Bounds& meshes)
		{
			for (double spacing = ProbeSpacing;; spacing *= 2.0)
			{
				math::Vector3d origin;
				std::array<int, 3> count{};
				std::size_t total = 1;
				for (std::size_t axis = 0; axis < 3; ++axis)
				{
					origin[axis] = std::floor(meshes.min[axis] / spacing - 1.0) * spacing;
					count[axis] = static_cast<int>(std::floor((meshes.max[axis] - origin[axis]) / spacing)) + 2;
					total *= static_cast<std::size_t>(count[axis]);
				}
				if (total <= MaxProbes)
					return BounceProbes(origin, spacing, count);
			}
		}

		/// A grid point's cube from its sightings: what each texel seen gives off, onto the faces turned toward it. Nullopt
		/// inside something solid
		std::optional<world::LightCube> CubeOf(const std::uint32_t* seen, const std::vector<math::Vector3d>& given)
		{
			static const std::array<math::Vector3d, 6> axes{math::Vector3d{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
			std::array<math::Vector3d, 6> faces{};
			int backs = 0;
			for (int k = 0; k < LineDirections; ++k)
			{
				for (int side = 0; side < 2; ++side)
				{
					auto texel = seen[k * 2 + side];
					if (texel == Back)
						++backs;
					if (texel >= Back)
						continue;
					auto looking = SphereDirections()[static_cast<std::size_t>(k)] * (side == 0 ? 1.0 : -1.0);
					for (std::size_t face = 0; face < 6; ++face)
					{
						double facing = math::Dot(axes[face], looking);
						if (facing > 0.0)
							faces[face] += given[texel] * facing;
					}
				}
			}
			if (backs > SolidShare * 2 * LineDirections)
				return std::nullopt;
			// each of the 2 * LineDirections ways looked is that share of the sphere, and a texel gives its light off over pi
			world::LightCube cube;
			for (std::size_t face = 0; face < 6; ++face)
				cube.faces[face] = (faces[face] * (2.0 / LineDirections)).ToFloat();
			return cube;
		}

		/// Bounced light evened out over each texel and its neighbours that have sightings, which is all that texels
		/// without any get
		void Smooth(const Surfaces& surfaces, const Sightings& sightings, std::vector<math::Vector3d>& light)
		{
			auto smoothed = light;
			for (const auto& part : surfaces.parts)
			{
				int width = part.texture->width, height = part.texture->height;
				for (int y = 0; y < height; ++y)
				{
					for (int x = 0; x < width; ++x)
					{
						math::Vector3d sum{};
						int count = 0;
						for (int ny = std::max(y - 1, 0); ny <= std::min(y + 1, height - 1); ++ny)
						{
							for (int nx = std::max(x - 1, 0); nx <= std::min(x + 1, width - 1); ++nx)
							{
								auto t = part.first + static_cast<std::uint32_t>(ny * width + nx);
								if (sightings.Any(t))
								{
									sum += light[t];
									++count;
								}
							}
						}
						if (count)
							smoothed[part.first + static_cast<std::uint32_t>(y * width + x)] = sum * (1.0 / count);
					}
				}
			}
			light = std::move(smoothed);
		}
	}

	void AddBouncedLight(const Level& level, LevelLight& light, int threads)
	{
		auto surfaces = SurfacesOf(level, light);
		if (surfaces.facets.empty())
			return;
		threads = std::max(threads, 1);
		auto probes = ProbeGrid(surfaces.meshes);
		std::vector<math::Vector3d> points(probes.Count());
		for (std::size_t p = 0; p < points.size(); ++p)
			points[p] = probes.Point(p);
		std::vector<std::uint32_t> probeSeen;
		auto sightings = Look(surfaces, points, probeSeen, threads);

		std::vector<math::Vector3d> direct(surfaces.texels);
		for (const auto& part : surfaces.parts)
		{
			const auto& bouncing = part.texture->bouncing.empty() ? part.texture->texels : part.texture->bouncing;
			for (std::size_t t = 0; t < bouncing.size(); ++t)
				direct[part.first + t] = math::Vector3d(bouncing[t]);
		}
		std::vector<math::Vector3d> bounced(surfaces.texels);
		for (int bounce = 0; bounce < BounceCount; ++bounce)
		{
			bounced = Gather(surfaces, sightings, direct, bounced, threads);
			Smooth(surfaces, sightings, bounced);
		}
		auto given = Given(surfaces, direct, bounced);
		for (std::size_t p = 0; p < points.size(); ++p)
		{
			if (auto cube = CubeOf(&probeSeen[p * 2 * LineDirections], given))
				probes.Set(p, *cube);
		}
		light.probes = std::move(probes);
		for (const auto& part : surfaces.parts)
		{
			for (std::size_t t = 0; t < part.texture->texels.size(); ++t)
				part.texture->texels[t] = (math::Vector3d(part.texture->texels[t]) + bounced[part.first + t]).ToFloat();
		}
	}
}
