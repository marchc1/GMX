#include "gmx/world/paths.h"

#include <algorithm>
#include <cmath>
#include <format>

namespace gmx::world
{
	namespace
	{
		constexpr double CellSize = 8192.0;

		bool Inside(const partition::Bounds& box, const math::Vector3d& p)
		{
			return p.x >= box.min.x && p.x < box.max.x && p.y >= box.min.y && p.y < box.max.y && p.z >= box.min.z && p.z < box.max.z;
		}
	}

	PathsGenerator::PathsGenerator(Settings settings, std::vector<Feature> features, std::vector<const Generator*> ground)
		: settings_(std::move(settings)), grid_(std::move(features), CellSize, 0.0), ground_(std::move(ground))
	{
		double widest = 0.0;
		for (const auto& feature : grid_.All())
			widest = std::max(widest, static_cast<double>(feature.size));
		grid_ = FeatureGrid(std::vector<Feature>(grid_.All()), CellSize, widest * 0.5);
	}

	double PathsGenerator::GroundUnder(double x, double y) const
	{
		for (const auto* ground : ground_)
		{
			if (auto height = ground->GroundAt(x, y))
				return *height;
		}
		return 0.0;
	}

	Occupancy PathsGenerator::OccupancyIn(const partition::Bounds& region) const
	{
		if (grid_.Near(region.min.x, region.min.y, region.max.x, region.max.y).empty())
			return Occupancy::Empty;
		auto grown = region;
		grown.min.z -= settings_.lift;
		grown.max.z += settings_.lift;
		for (const auto* ground : ground_)
		{
			if (ground->OccupancyIn(grown) != Occupancy::Empty)
				return Occupancy::Maybe;
		}
		return Occupancy::Empty;
	}

	void PathsGenerator::Generate(const ChunkRequest& request, std::span<const Stamp>, const LayerReads&, ChunkContent& content) const
	{
		const auto& box = request.bounds;
		auto& mesh = content.mesh;
		for (const auto* feature : grid_.Near(box.min.x, box.min.y, box.max.x, box.max.y))
		{
			if (feature->points.size() < 2 || feature->style >= settings_.materials.size())
				continue;
			double width = feature->size;
			if (request.detail > 0 && width < settings_.farWidth)
				continue;
			// points along the line, step apart or closer
			std::vector<math::Vector3d> along;
			std::vector<double> distance;
			double total = 0.0;
			for (std::size_t i = 0; i + 1 < feature->points.size(); ++i)
			{
				auto a = feature->points[i], b = feature->points[i + 1];
				double length = std::hypot(b.x - a.x, b.y - a.y);
				auto pieces = std::max<std::size_t>(1, static_cast<std::size_t>(std::ceil(length / std::ldexp(settings_.step, request.detail))));
				for (std::size_t k = 0; k < pieces; ++k)
				{
					double t = static_cast<double>(k) / static_cast<double>(pieces);
					along.push_back({a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, 0.0});
					distance.push_back(total + length * t);
				}
				total += length;
			}
			along.push_back(feature->points.back());
			distance.push_back(total);
			bool bridge = feature->flags & Feature::Bridge;
			double startZ = GroundUnder(along.front().x, along.front().y);
			double endZ = GroundUnder(along.back().x, along.back().y);

			auto material = mesh.Material(settings_.materials[feature->style]);
			std::vector<std::uint32_t> left, right;
			for (std::size_t i = 0; i < along.size(); ++i)
			{
				const auto& before = along[i == 0 ? 0 : i - 1];
				const auto& after = along[std::min(i + 1, along.size() - 1)];
				double dx = after.x - before.x, dy = after.y - before.y;
				double length = std::hypot(dx, dy);
				if (length <= 0.0)
					dx = 1.0, dy = 0.0, length = 1.0;
				math::Vector3d side{-dy / length * width * 0.5, dx / length * width * 0.5, 0.0};
				for (auto [out, sign] : {std::pair{&left, 1.0}, std::pair{&right, -1.0}})
				{
					math::Vector3d at{along[i].x + side.x * sign, along[i].y + side.y * sign, 0.0};
					at.z = (bridge ? startZ + (endZ - startZ) * (total > 0.0 ? distance[i] / total : 0.0) : GroundUnder(at.x, at.y)) + settings_.lift;
					MeshVertex vertex;
					vertex.position = at;
					vertex.texture[0] = settings_.u.At(at);
					vertex.texture[1] = settings_.v.At(at);
					out->push_back(static_cast<std::uint32_t>(mesh.vertices.size()));
					mesh.vertices.push_back(vertex);
				}
			}
			for (std::size_t i = 0; i + 1 < along.size(); ++i)
			{
				// clockwise seen from above
				for (const auto& triangle : {std::array{left[i], left[i + 1], right[i + 1]}, std::array{left[i], right[i + 1], right[i]}})
				{
					auto middle = (mesh.vertices[triangle[0]].position + mesh.vertices[triangle[1]].position + mesh.vertices[triangle[2]].position) / 3.0;
					if (Inside(box, middle))
						mesh.triangles.push_back({triangle, material});
				}
			}
		}
		// vertices no triangle kept
		std::vector<std::uint32_t> renumber(mesh.vertices.size(), ~0u);
		std::vector<MeshVertex> kept;
		for (auto& triangle : mesh.triangles)
		{
			for (auto& corner : triangle.vertices)
			{
				if (renumber[corner] == ~0u)
				{
					renumber[corner] = static_cast<std::uint32_t>(kept.size());
					kept.push_back(mesh.vertices[corner]);
				}
				corner = renumber[corner];
			}
		}
		mesh.vertices = std::move(kept);
	}

	std::vector<std::string> SplitList(std::string_view text)
	{
		std::vector<std::string> out;
		std::size_t start = 0;
		while (start <= text.size())
		{
			auto end = text.find(';', start);
			auto item = text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
			while (!item.empty() && item.front() == ' ')
				item.remove_prefix(1);
			while (!item.empty() && item.back() == ' ')
				item.remove_suffix(1);
			if (!item.empty())
				out.emplace_back(item);
			if (end == std::string_view::npos)
				break;
			start = end + 1;
		}
		return out;
	}

	std::expected<std::vector<Feature>, std::string> FeaturesFrom(const KeyValues& settings, const GeneratorContext& context)
	{
		auto file = settings.Get("file");
		if (!file || file->empty())
			return std::unexpected("needs a file");
		if (!context.mapFile)
			return std::unexpected("the map's files can't be read here");
		auto bytes = context.mapFile(*file);
		if (!bytes)
			return std::unexpected(std::format("the map has no {}", *file));
		auto features = ParseFeatures(*bytes);
		if (!features)
			return std::unexpected(std::format("{}: {}", *file, features.error()));
		if (context.reads.empty())
			return std::unexpected("needs reads: the layers whose ground it stands on");
		return features;
	}

	std::expected<std::unique_ptr<Generator>, std::string> MakePathsGenerator(const KeyValues& settings, const GeneratorContext& context)
	{
		PathsGenerator::Settings made;
		made.materials = SplitList(settings.Get("materials").value_or(""));
		if (made.materials.empty())
			return std::unexpected("needs materials");
		made.lift = settings.Number("lift").value_or(made.lift);
		made.step = settings.Number("step").value_or(made.step);
		made.farWidth = settings.Number("farwidth").value_or(made.farWidth);
		if (!(made.step >= 1.0))
			return std::unexpected("step must be 1 or more");
		for (auto [key, axis] : {std::pair{"uaxis", &made.u}, std::pair{"vaxis", &made.v}})
		{
			auto text = settings.Get(key);
			if (!text)
				continue;
			auto parsed = TextureAxis::Parse(*text);
			if (!parsed)
				return std::unexpected(std::format("{} \"{}\" isn't \"[x y z shift] scale\"", key, *text));
			*axis = *parsed;
		}
		auto features = FeaturesFrom(settings, context);
		if (!features)
			return std::unexpected(features.error());
		return std::make_unique<PathsGenerator>(std::move(made), std::move(*features), context.reads);
	}
}
