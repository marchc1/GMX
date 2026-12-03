#include "gmx/world/footprints.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <format>

namespace gmx::world
{
	namespace
	{
		constexpr double CellSize = 8192.0;

		double SignedArea(std::span<const math::Vector3d> outline)
		{
			double sum = 0.0;
			for (std::size_t i = 0; i < outline.size(); ++i)
			{
				const auto& a = outline[i];
				const auto& b = outline[(i + 1) % outline.size()];
				sum += a.x * b.y - b.x * a.y;
			}
			return sum * 0.5;
		}

		double Cross(const math::Vector3d& o, const math::Vector3d& a, const math::Vector3d& b)
		{
			return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
		}
	}

	std::vector<std::array<std::size_t, 3>> Triangulate(std::span<const math::Vector3d> outline)
	{
		std::vector<std::array<std::size_t, 3>> triangles;
		if (outline.size() < 3)
			return triangles;
		// counter-clockwise from above to clip, each ear then flipped
		std::vector<std::size_t> left(outline.size());
		for (std::size_t i = 0; i < left.size(); ++i)
			left[i] = i;
		if (SignedArea(outline) < 0.0)
			std::ranges::reverse(left);
		std::size_t guard = 0;
		while (left.size() > 3 && guard++ < outline.size() * outline.size())
		{
			bool clipped = false;
			for (std::size_t i = 0; i < left.size(); ++i)
			{
				auto a = left[(i + left.size() - 1) % left.size()], b = left[i], c = left[(i + 1) % left.size()];
				if (Cross(outline[a], outline[b], outline[c]) <= 0.0)
					continue;
				bool empty = std::ranges::none_of(left, [&](std::size_t p) {
					if (p == a || p == b || p == c)
						return false;
					return Cross(outline[a], outline[b], outline[p]) >= 0.0 && Cross(outline[b], outline[c], outline[p]) >= 0.0 &&
						Cross(outline[c], outline[a], outline[p]) >= 0.0;
				});
				if (!empty)
					continue;
				triangles.push_back({a, c, b});
				left.erase(left.begin() + static_cast<std::ptrdiff_t>(i));
				clipped = true;
				break;
			}
			if (!clipped)
				break;
		}
		if (left.size() == 3)
			triangles.push_back({left[0], left[2], left[1]});
		return triangles;
	}

	FootprintsGenerator::FootprintsGenerator(Settings settings, std::vector<Feature> features, std::vector<const Generator*> ground)
		: settings_(std::move(settings)), grid_(std::move(features), CellSize, 0.0), ground_(std::move(ground))
	{
	}

	double FootprintsGenerator::GroundUnder(double x, double y, int detail) const
	{
		for (const auto* ground : ground_)
		{
			if (auto height = ground->SurfaceAt(x, y, detail))
				return *height;
		}
		return 0.0;
	}

	Occupancy FootprintsGenerator::OccupancyIn(const partition::Bounds& region) const
	{
		if (grid_.Near(region.min.x, region.min.y, region.max.x, region.max.y).empty())
			return Occupancy::Empty;
		auto grown = region;
		grown.min.z -= settings_.sink;
		for (const auto* ground : ground_)
		{
			if (ground->OccupancyIn(grown) != Occupancy::Empty)
				return Occupancy::Maybe;
		}
		return Occupancy::Empty;
	}

	void FootprintsGenerator::Generate(const ChunkRequest& request, std::span<const Stamp>, const LayerReads&, ChunkContent& content) const
	{
		const auto& box = request.bounds;
		auto& mesh = content.mesh;
		double least = request.detail == 0 ? 0.0 : settings_.farArea * std::pow(4.0, request.detail - 1);
		for (const auto* feature : grid_.Near(box.min.x, box.min.y, box.max.x, box.max.y))
		{
			const auto& outline = feature->points;
			if (outline.size() < 3 || settings_.walls.empty())
				continue;
			double area = std::abs(SignedArea(outline));
			if (area < least || area <= 0.0)
				continue;
			math::Vector3d middle{};
			for (const auto& point : outline)
				middle += point / static_cast<double>(outline.size());
			double low = GroundUnder(middle.x, middle.y, request.detail), high = low;
			for (const auto& point : outline)
			{
				double ground = GroundUnder(point.x, point.y, request.detail);
				low = std::min(low, ground);
				high = std::max(high, ground);
			}
			double base = low - settings_.sink;
			double top = high + feature->size;
			if (!(middle.x >= box.min.x && middle.x < box.max.x && middle.y >= box.min.y && middle.y < box.max.y && base >= box.min.z &&
					base < box.max.z))
				continue;

			// walls, clockwise seen from outside
			const auto& walls = request.detail > 0 && !settings_.farWalls.empty() ? settings_.farWalls : settings_.walls;
			const auto& choices = walls[feature->style % walls.size()];
			// the same pick on every machine
			auto pick = std::bit_cast<std::uint64_t>(outline[0].x) * 0x9e3779b97f4a7c15ull ^ std::bit_cast<std::uint64_t>(outline[0].y);
			pick ^= pick >> 29;
			pick *= 0xbf58476d1ce4e5b9ull;
			pick ^= pick >> 32;
			auto wall = mesh.Material(choices[pick % choices.size()]);
			bool counter = SignedArea(outline) > 0.0;
			double run = 0.0;
			for (std::size_t i = 0; i < outline.size(); ++i)
			{
				auto a = outline[i], b = outline[(i + 1) % outline.size()];
				if (!counter)
					std::swap(a, b);
				double length = std::hypot(b.x - a.x, b.y - a.y);
				auto corner = [&](const math::Vector3d& at, double z, double s) {
					MeshVertex vertex;
					vertex.position = {at.x, at.y, z};
					vertex.texture[0] = s / 0.25;
					vertex.texture[1] = -(z - low) / 0.25;
					mesh.vertices.push_back(vertex);
					return static_cast<std::uint32_t>(mesh.vertices.size() - 1);
				};
				auto bottomLeft = corner(a, base, run), bottomRight = corner(b, base, run + length);
				auto topRight = corner(b, top, run + length), topLeft = corner(a, top, run);
				mesh.triangles.push_back({{topLeft, topRight, bottomRight}, wall});
				mesh.triangles.push_back({{topLeft, bottomRight, bottomLeft}, wall});
				run += length;
			}
			// the roof
			auto roof = mesh.Material(request.detail > 0 && !settings_.farRoof.empty() ? settings_.farRoof : settings_.roof);
			auto first = static_cast<std::uint32_t>(mesh.vertices.size());
			for (const auto& point : outline)
			{
				MeshVertex vertex;
				vertex.position = {point.x, point.y, top};
				vertex.texture[0] = point.x / 0.25;
				vertex.texture[1] = -point.y / 0.25;
				mesh.vertices.push_back(vertex);
			}
			for (const auto& triangle : Triangulate(outline))
				mesh.triangles.push_back({{first + static_cast<std::uint32_t>(triangle[0]), first + static_cast<std::uint32_t>(triangle[1]),
										   first + static_cast<std::uint32_t>(triangle[2])},
					roof});
		}
	}

	std::expected<std::unique_ptr<Generator>, std::string> MakeFootprintsGenerator(const KeyValues& settings, const GeneratorContext& context)
	{
		FootprintsGenerator::Settings made;
		auto byStyle = [](std::string_view text) {
			std::vector<std::vector<std::string>> out;
			for (const auto& style : SplitList(text))
			{
				std::vector<std::string> choices;
				for (auto at = style.begin(); at != style.end();)
				{
					auto comma = std::find(at, style.end(), ',');
					std::string choice(at, comma);
					std::erase(choice, ' ');
					if (!choice.empty())
						choices.push_back(std::move(choice));
					at = comma == style.end() ? comma : comma + 1;
				}
				if (!choices.empty())
					out.push_back(std::move(choices));
			}
			return out;
		};
		made.walls = byStyle(settings.Get("walls").value_or(""));
		made.farWalls = byStyle(settings.Get("farwalls").value_or(""));
		made.farRoof = std::string(settings.Get("farroof").value_or(""));
		if (made.walls.empty())
			return std::unexpected("needs walls");
		made.roof = std::string(settings.Get("roof").value_or(""));
		if (made.roof.empty())
			return std::unexpected("needs a roof");
		made.sink = settings.Number("sink").value_or(made.sink);
		made.farArea = settings.Number("fararea").value_or(made.farArea);
		auto features = FeaturesFrom(settings, context);
		if (!features)
			return std::unexpected(features.error());
		return std::make_unique<FootprintsGenerator>(std::move(made), std::move(*features), context.reads);
	}
}
