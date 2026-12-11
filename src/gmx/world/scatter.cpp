#include "gmx/world/scatter.h"

#include "gmx/world/keyvalue_text.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <bit>

namespace gmx::world
{
	namespace
	{
		/// splitmix64
		class Random
		{
		public:
			explicit Random(std::uint64_t seed) : state_(seed) {}

			std::uint64_t Next()
			{
				std::uint64_t x = (state_ += 0x9e3779b97f4a7c15ull);
				x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
				x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
				return x ^ (x >> 31);
			}

			/// From 0 up to 1
			double Unit() { return static_cast<double>(Next() >> 11) / 9007199254740992.0; }

		private:
			std::uint64_t state_;
		};

		std::uint64_t Mix(std::uint64_t a, std::uint64_t b)
		{
			return Random(a ^ (b * 0x9e3779b97f4a7c15ull)).Next();
		}

		std::vector<std::string_view> Split(std::string_view text, char by)
		{
			std::vector<std::string_view> out;
			while (!text.empty())
			{
				auto at = text.find(by);
				auto part = text.substr(0, at);
				while (!part.empty() && part.front() == ' ')
					part.remove_prefix(1);
				while (!part.empty() && part.back() == ' ')
					part.remove_suffix(1);
				if (!part.empty())
					out.push_back(part);
				if (at == std::string_view::npos)
					break;
				text.remove_prefix(at + 1);
			}
			return out;
		}

		bool SameName(std::string_view a, std::string_view b)
		{
			return std::ranges::equal(a, b, [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); });
		}

		/// Seen from above
		double DistanceToTriangle(double x, double y, const std::array<math::Vector3d, 3>& corners)
		{
			double nearest = std::numeric_limits<double>::max();
			int sides = 0;
			for (std::size_t k = 0; k < 3; ++k)
			{
				const auto& a = corners[k];
				const auto& b = corners[(k + 1) % 3];
				double ex = b.x - a.x, ey = b.y - a.y;
				double cross = ex * (y - a.y) - ey * (x - a.x);
				sides += cross > 0.0 ? 1 : cross < 0.0 ? -1 : 0;
				double length = ex * ex + ey * ey;
				double t = length > 0.0 ? std::clamp(((x - a.x) * ex + (y - a.y) * ey) / length, 0.0, 1.0) : 0.0;
				nearest = std::min(nearest, std::hypot(x - (a.x + ex * t), y - (a.y + ey * t)));
			}
			// on the same side of all three edges
			return std::abs(sides) == 3 ? 0.0 : nearest;
		}

		/// The avoided layers' triangles by square cells
		class AvoidGrid
		{
		public:
			static constexpr double Cell = 512.0;

			void Add(const TriangleMesh& mesh)
			{
				for (const auto& triangle : mesh.triangles)
				{
					std::array corners{mesh.vertices[triangle.vertices[0]].position, mesh.vertices[triangle.vertices[1]].position,
						mesh.vertices[triangle.vertices[2]].position};
					auto index = triangles_.size();
					triangles_.push_back(corners);
					auto [minX, maxX] = std::minmax({corners[0].x, corners[1].x, corners[2].x});
					auto [minY, maxY] = std::minmax({corners[0].y, corners[1].y, corners[2].y});
					for (auto cy = CellOf(minY); cy <= CellOf(maxY); ++cy)
					{
						for (auto cx = CellOf(minX); cx <= CellOf(maxX); ++cx)
							cells_[{cx, cy}].push_back(index);
					}
				}
			}

			bool Near(double x, double y, double clearance) const
			{
				for (auto cy = CellOf(y - clearance); cy <= CellOf(y + clearance); ++cy)
				{
					for (auto cx = CellOf(x - clearance); cx <= CellOf(x + clearance); ++cx)
					{
						auto found = cells_.find({cx, cy});
						if (found == cells_.end())
							continue;
						for (auto index : found->second)
						{
							if (DistanceToTriangle(x, y, triangles_[index]) <= clearance)
								return true;
						}
					}
				}
				return false;
			}

		private:
			static std::int64_t CellOf(double at) { return static_cast<std::int64_t>(std::floor(at / Cell)); }

			std::vector<std::array<math::Vector3d, 3>> triangles_;
			std::map<std::pair<std::int64_t, std::int64_t>, std::vector<std::size_t>> cells_;
		};

		/// A mesh's triangles by square cells, to find the one under a point
		class TriangleFinder
		{
		public:
			static constexpr double Cell = 512.0;

			struct Found
			{
				std::size_t triangle = 0;
				/// The point is a + (b - a) u + (c - a) v
				double u = 0.0;
				double v = 0.0;
			};

			explicit TriangleFinder(const TriangleMesh& mesh) : mesh_(mesh)
			{
				for (std::size_t t = 0; t < mesh.triangles.size(); ++t)
				{
					const auto& corners = mesh.triangles[t].vertices;
					const auto& a = mesh.vertices[corners[0]].position;
					const auto& b = mesh.vertices[corners[1]].position;
					const auto& c = mesh.vertices[corners[2]].position;
					auto [minX, maxX] = std::minmax({a.x, b.x, c.x});
					auto [minY, maxY] = std::minmax({a.y, b.y, c.y});
					for (auto cy = CellOf(minY); cy <= CellOf(maxY); ++cy)
					{
						for (auto cx = CellOf(minX); cx <= CellOf(maxX); ++cx)
							cells_[{cx, cy}].push_back(t);
					}
				}
			}

			std::optional<Found> At(double x, double y) const
			{
				auto found = cells_.find({CellOf(x), CellOf(y)});
				if (found == cells_.end())
					return std::nullopt;
				for (auto t : found->second)
				{
					const auto& corners = mesh_.triangles[t].vertices;
					const auto& a = mesh_.vertices[corners[0]].position;
					const auto& b = mesh_.vertices[corners[1]].position;
					const auto& c = mesh_.vertices[corners[2]].position;
					double e1x = b.x - a.x, e1y = b.y - a.y, e2x = c.x - a.x, e2y = c.y - a.y;
					double det = e1x * e2y - e2x * e1y;
					if (det == 0.0)
						continue;
					double u = ((x - a.x) * e2y - e2x * (y - a.y)) / det;
					double v = (e1x * (y - a.y) - (x - a.x) * e1y) / det;
					if (u >= 0.0 && v >= 0.0 && u + v <= 1.0)
						return Found{t, u, v};
				}
				return std::nullopt;
			}

		private:
			static std::int64_t CellOf(double at) { return static_cast<std::int64_t>(std::floor(at / Cell)); }

			const TriangleMesh& mesh_;
			std::map<std::pair<std::int64_t, std::int64_t>, std::vector<std::size_t>> cells_;
		};
	}

	ScatterGenerator::ScatterGenerator(Settings settings, std::vector<std::string> reads, std::vector<const Generator*> readGenerators)
		: settings_(std::move(settings)), reads_(std::move(reads)), readGenerators_(std::move(readGenerators))
	{
		for (const auto& model : settings_.models)
			totalWeight_ += model.weight;
	}

	Occupancy ScatterGenerator::OccupancyIn(const partition::Bounds& region) const
	{
		for (const auto* generator : readGenerators_)
		{
			if (generator->OccupancyIn(region) != Occupancy::Empty)
				return Occupancy::Maybe;
		}
		return Occupancy::Empty;
	}

	void ScatterGenerator::Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
		ChunkContent& content) const
	{
		int detail = request.detail;
		if (detail > settings_.farDetail || totalWeight_ <= 0.0 || !(settings_.density > 0.0))
			return;
		double flattest = std::cos(settings_.maxSlope * std::numbers::pi / 180.0);
		auto avoided = [&](std::string_view layer) { return std::ranges::find(settings_.avoid, layer) != settings_.avoid.end(); };
		AvoidGrid avoid;
		for (const auto& layer : settings_.avoid)
		{
			if (const auto* layerContent = reads.Of(layer))
				avoid.Add(layerContent->mesh);
		}
		const auto& box = request.bounds;
		// a place a square this big, somewhere in it, with its own turn, size and model. A coarser detail keeps one place a
		// block of 2^levels squares each way, one the next finer detail keeps too: a quarter as many places every other detail
		double spacing = 1000.0 / std::sqrt(settings_.density);
		int levels = (detail + 1) / 2;
		double blockSize = std::ldexp(spacing, levels);
		auto chosen = [&](std::int64_t i, std::int64_t j) {
			for (int level = levels; level > 0; --level)
			{
				auto pick = Mix(Mix(settings_.seed, std::bit_cast<std::uint64_t>(i)), Mix(std::bit_cast<std::uint64_t>(j), static_cast<std::uint64_t>(level))) & 3;
				i = i * 2 + static_cast<std::int64_t>(pick & 1);
				j = j * 2 + static_cast<std::int64_t>(pick >> 1);
			}
			return std::pair{i, j};
		};
		for (std::size_t r = 0; r < reads_.size(); ++r)
		{
			const auto* ground = reads.Of(reads_[r]);
			if (!ground || avoided(reads_[r]))
				continue;
			const auto& mesh = ground->mesh;
			std::vector<bool> allowed(mesh.materials.size(), settings_.materials.empty());
			for (std::size_t m = 0; m < mesh.materials.size(); ++m)
			{
				for (const auto& name : settings_.materials)
					allowed[m] = allowed[m] || SameName(name, mesh.materials[m]);
			}
			TriangleFinder finder(mesh);
			for (auto bx = static_cast<std::int64_t>(std::floor(box.min.x / blockSize)); bx <= static_cast<std::int64_t>(std::floor(box.max.x / blockSize)); ++bx)
			{
				for (auto by = static_cast<std::int64_t>(std::floor(box.min.y / blockSize)); by <= static_cast<std::int64_t>(std::floor(box.max.y / blockSize)); ++by)
				{
					auto [i, j] = chosen(bx, by);
					Random random(Mix(Mix(settings_.seed, std::bit_cast<std::uint64_t>(i)), Mix(std::bit_cast<std::uint64_t>(j), r)));
					double x = (static_cast<double>(i) + random.Unit()) * spacing;
					double y = (static_cast<double>(j) + random.Unit()) * spacing;
					if (x < box.min.x || x >= box.max.x || y < box.min.y || y >= box.max.y)
						continue;
					auto found = finder.At(x, y);
					if (!found)
						continue;
					const auto& triangle = mesh.triangles[found->triangle];
					if (triangle.material >= allowed.size() || !allowed[triangle.material] || TriangleNormal(mesh, triangle).z < flattest)
						continue;
					double u = found->u, v = found->v;
					const auto& a = mesh.vertices[triangle.vertices[0]].position;
					const auto& b = mesh.vertices[triangle.vertices[1]].position;
					const auto& c = mesh.vertices[triangle.vertices[2]].position;
					auto at = a + (b - a) * u + (c - a) * v;
					if (at.z < box.min.z || at.z >= box.max.z)
						continue;
					if (settings_.blendTexture > 0)
					{
						auto k = static_cast<std::size_t>(settings_.blendTexture - 1);
						auto shareAt = [&](std::size_t corner) {
							const auto& blend = mesh.vertices[triangle.vertices[corner]].blend;
							double total = static_cast<double>(blend[0]) + blend[1] + blend[2] + blend[3];
							return total > 0.0 ? blend[k] / total : 0.0;
						};
						double share = shareAt(0) * (1.0 - u - v) + shareAt(1) * u + shareAt(2) * v;
						if (share < settings_.blendShare)
							continue;
					}
					double yaw = random.Unit() * 360.0;
					double scale = settings_.minScale + (settings_.maxScale - settings_.minScale) * random.Unit();
					double pick = random.Unit() * totalWeight_;
					const Model* model = &settings_.models.back();
					for (const auto& candidate : settings_.models)
					{
						if (pick < candidate.weight)
						{
							model = &candidate;
							break;
						}
						pick -= candidate.weight;
					}
					bool cleared = std::ranges::any_of(stamps, [&](const Stamp& stamp) {
						return stamp.kind == Stamp::Kind::Clear && at.x >= stamp.region.min.x && at.x <= stamp.region.max.x &&
							at.y >= stamp.region.min.y && at.y <= stamp.region.max.y && at.z >= stamp.region.min.z && at.z <= stamp.region.max.z;
					});
					if (cleared || (!settings_.avoid.empty() && avoid.Near(at.x, at.y, settings_.clearance)))
						continue;
					at.z -= settings_.sink * scale;
					// far away they never fade
					content.props.push_back({model->name, at, {0.0f, static_cast<float>(yaw), 0.0f}, static_cast<float>(scale), settings_.skin,
						detail == 0 ? settings_.fadeMin : -1.0f, detail == 0 ? settings_.fadeMax : 0.0f});
				}
			}
		}
	}

	std::expected<std::unique_ptr<Generator>, std::string> MakeScatterGenerator(const KeyValues& settings, const GeneratorContext& context)
	{
		ScatterGenerator::Settings made;
		for (auto entry : Split(settings.Get("models").value_or(""), ';'))
		{
			ScatterGenerator::Model model;
			auto colon = entry.rfind(':');
			if (colon != std::string_view::npos)
			{
				auto weight = entry.substr(colon + 1);
				if (std::from_chars(weight.data(), weight.data() + weight.size(), model.weight).ec != std::errc{} || !(model.weight >= 0.0))
					return std::unexpected(std::format("models: \"{}\" has a weight that isn't a number", entry));
				entry = entry.substr(0, colon);
			}
			model.name = std::string(entry);
			made.models.push_back(std::move(model));
		}
		if (made.models.empty())
			return std::unexpected("needs models");
		auto reads = Split(settings.Get("reads").value_or(""), ' ');
		if (reads.empty())
			return std::unexpected("needs reads: the layers to stand them on");
		if (auto density = settings.Number("density"))
			made.density = *density;
		if (auto slope = settings.Number("maxslope"))
			made.maxSlope = *slope;
		if (auto sink = settings.Number("sink"))
			made.sink = *sink;
		if (auto skin = settings.Number("skin"))
		{
			if (*skin < 0.0 || *skin != std::floor(*skin) || *skin > 1000.0)
				return std::unexpected(std::format("skin {} isn't a whole number from 0", *skin));
			made.skin = static_cast<int>(*skin);
		}
		if (auto fade = settings.Number("fademindist"))
			made.fadeMin = static_cast<float>(*fade);
		if (auto fade = settings.Number("fademaxdist"))
		{
			if (*fade < 0.0)
				return std::unexpected(std::format("fademaxdist {} is negative", *fade));
			made.fadeMax = static_cast<float>(*fade);
		}
		if (auto scale = settings.Get("scale"))
		{
			auto numbers = NumbersIn(*scale);
			if (numbers.size() != 2 || numbers[0] <= 0.0 || numbers[1] < numbers[0])
				return std::unexpected(std::format("scale \"{}\" isn't \"min max\"", *scale));
			made.minScale = numbers[0];
			made.maxScale = numbers[1];
		}
		if (auto text = settings.Get("seed"))
		{
			auto [end, error] = std::from_chars(text->data(), text->data() + text->size(), made.seed);
			if (error != std::errc{} || end != text->data() + text->size())
				return std::unexpected(std::format("seed \"{}\" isn't a whole number from 0 to 2^64 - 1", *text));
		}
		for (auto material : Split(settings.Get("materials").value_or(""), ';'))
			made.materials.emplace_back(material);
		if (auto text = settings.Get("onblend"))
		{
			auto numbers = NumbersIn(*text);
			if (numbers.size() != 2 || numbers[0] < 1.0 || numbers[0] > 4.0 || numbers[0] != std::floor(numbers[0]) || numbers[1] < 0.0 ||
				numbers[1] > 1.0)
				return std::unexpected(std::format("onblend \"{}\" isn't \"texture share\", texture 1 to 4 and share 0 to 1", *text));
			made.blendTexture = static_cast<int>(numbers[0]);
			made.blendShare = numbers[1];
		}
		for (auto layer : Split(settings.Get("avoid").value_or(""), ' '))
		{
			if (std::ranges::find(reads, layer) == reads.end())
				return std::unexpected(std::format("avoids \"{}\", which it doesn't read", layer));
			made.avoid.emplace_back(layer);
		}
		if (auto clearance = settings.Number("clearance"))
		{
			if (!(*clearance >= 0.0))
				return std::unexpected(std::format("clearance {} is negative", *clearance));
			made.clearance = *clearance;
		}
		if (auto farDetail = settings.Number("fardetail"))
		{
			if (!(*farDetail >= 0.0 && *farDetail <= 16.0))
				return std::unexpected(std::format("fardetail {} isn't 0 to 16", *farDetail));
			made.farDetail = static_cast<int>(*farDetail);
		}
		std::vector<std::string> names;
		for (auto read : reads)
			names.emplace_back(read);
		return std::make_unique<ScatterGenerator>(std::move(made), std::move(names), context.reads);
	}
}
