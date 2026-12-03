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

		/// Two triangles of the corners, clockwise seen from the front, kept if their middle is in the box
		void AddQuad(TriangleMesh& mesh, const partition::Bounds& box, std::array<std::uint32_t, 4> corners, std::uint32_t material)
		{
			for (const auto& triangle : {std::array{corners[0], corners[1], corners[2]}, std::array{corners[0], corners[2], corners[3]}})
			{
				auto middle = (mesh.vertices[triangle[0]].position + mesh.vertices[triangle[1]].position + mesh.vertices[triangle[2]].position) / 3.0;
				if (Inside(box, middle))
					mesh.triangles.push_back({triangle, material});
			}
		}

		/// For upright faces: s along them, both a quarter unit a texel
		std::uint32_t AddUpright(TriangleMesh& mesh, const math::Vector3d& at, double s)
		{
			MeshVertex vertex;
			vertex.position = at;
			vertex.texture[0] = s / 0.25;
			vertex.texture[1] = -at.z / 0.25;
			mesh.vertices.push_back(vertex);
			return static_cast<std::uint32_t>(mesh.vertices.size() - 1);
		}
	}

	PathsGenerator::PathsGenerator(Settings settings, std::vector<Feature> features, std::vector<const Generator*> ground)
		: settings_(std::move(settings)), grid_(std::move(features), CellSize, 0.0), ground_(std::move(ground))
	{
		double widest = 0.0;
		for (const auto& feature : grid_.All())
			widest = std::max(widest, static_cast<double>(feature.size));
		margin_ = widest * 0.5;
		grid_ = FeatureGrid(std::vector<Feature>(grid_.All()), CellSize, margin_);
		for (const auto& feature : grid_.All())
		{
			if ((feature.flags & Feature::Bridge) && feature.points.size() >= 2)
				bridges_.push_back(&feature);
		}
	}

	double PathsGenerator::GroundUnder(double x, double y, int detail) const
	{
		for (const auto* ground : ground_)
		{
			if (auto height = ground->SurfaceAt(x, y, detail))
				return *height;
		}
		return 0.0;
	}

	void PathsGenerator::AddBridge(TriangleMesh& mesh, const partition::Bounds& box, const std::vector<math::Vector3d>& along,
		const std::vector<double>& distance, const std::vector<std::uint32_t>& left, const std::vector<std::uint32_t>& right,
		std::uint32_t topMaterial, int detail) const
	{
		auto material = settings_.bridgeMaterial.empty() ? topMaterial : mesh.Material(settings_.bridgeMaterial);
		auto at = [&](std::uint32_t vertex) { return mesh.vertices[vertex].position; };
		auto lower = [&](math::Vector3d p) { return p - math::Vector3d{0.0, 0.0, settings_.deck}; };
		for (std::size_t i = 0; settings_.deck > 0.0 && i + 1 < along.size(); ++i)
		{
			auto l0 = at(left[i]), l1 = at(left[i + 1]), r0 = at(right[i]), r1 = at(right[i + 1]);
			double s0 = distance[i], s1 = distance[i + 1];
			// the left side faces left, the right side right, the underside down
			AddQuad(mesh, box, {AddUpright(mesh, l1, -s1), AddUpright(mesh, l0, -s0), AddUpright(mesh, lower(l0), -s0), AddUpright(mesh, lower(l1), -s1)},
				material);
			AddQuad(mesh, box, {AddUpright(mesh, r0, s0), AddUpright(mesh, r1, s1), AddUpright(mesh, lower(r1), s1), AddUpright(mesh, lower(r0), s0)},
				material);
			std::array<std::uint32_t, 4> under;
			std::array corners{lower(r0), lower(r1), lower(l1), lower(l0)};
			for (std::size_t k = 0; k < 4; ++k)
			{
				MeshVertex vertex;
				vertex.position = corners[k];
				vertex.texture[0] = settings_.u.At(corners[k]);
				vertex.texture[1] = settings_.v.At(corners[k]);
				under[k] = static_cast<std::uint32_t>(mesh.vertices.size());
				mesh.vertices.push_back(vertex);
			}
			AddQuad(mesh, box, under, material);
		}

		double total = distance.back();
		if (!(settings_.pierSpacing > 0.0) || total < settings_.pierSpacing)
			return;
		auto count = static_cast<std::size_t>(std::floor(total / settings_.pierSpacing));
		// spread evenly, none at the ends
		double gap = total / static_cast<double>(count + 1);
		std::size_t segment = 0;
		for (std::size_t p = 1; p <= count; ++p)
		{
			double d = gap * static_cast<double>(p);
			while (segment + 2 < distance.size() && distance[segment + 1] < d)
				++segment;
			double t = std::clamp((d - distance[segment]) / std::max(distance[segment + 1] - distance[segment], 1e-9), 0.0, 1.0);
			auto deckAt = [&](const std::vector<std::uint32_t>& side) { return at(side[segment]) + (at(side[segment + 1]) - at(side[segment])) * t; };
			auto l = deckAt(left), r = deckAt(right);
			math::Vector3d middle = (l + r) * 0.5;
			math::Vector3d forward{along[segment + 1].x - along[segment].x, along[segment + 1].y - along[segment].y, 0.0};
			double length = std::hypot(forward.x, forward.y);
			if (length <= 0.0)
				continue;
			forward = forward / length * (settings_.pierWidth * 0.5);
			math::Vector3d across{-forward.y, forward.x, 0.0};
			double top = middle.z - settings_.deck;
			double ground = GroundUnder(middle.x, middle.y, detail);
			// none shorter than they're wide
			if (top - ground < settings_.pierWidth)
				continue;
			double bottom = ground - std::ldexp(settings_.lift, detail);
			// counter-clockwise from above, each wall's outside on the right going round
			std::array corners{middle - forward - across, middle + forward - across, middle + forward + across, middle - forward + across};
			double run = 0.0;
			for (std::size_t k = 0; k < 4; ++k)
			{
				auto a = corners[k], b = corners[(k + 1) % 4];
				double side = std::hypot(b.x - a.x, b.y - a.y);
				AddQuad(mesh, box,
					{AddUpright(mesh, {a.x, a.y, top}, run), AddUpright(mesh, {b.x, b.y, top}, run + side), AddUpright(mesh, {b.x, b.y, bottom}, run + side),
						AddUpright(mesh, {a.x, a.y, bottom}, run)},
					material);
				run += side;
			}
		}
	}

	double PathsGenerator::RiseAt(double distance, double total) const
	{
		constexpr double Pi = 3.14159265358979323846;
		if (!(total > 0.0))
			return 0.0;
		// the hump's steepest is rise * pi / total
		double rise = std::min(settings_.rise, 0.06 * total / Pi);
		return rise * std::sin(Pi * std::clamp(distance / total, 0.0, 1.0));
	}

	Occupancy PathsGenerator::OccupancyIn(const partition::Bounds& region) const
	{
		if (!grid_.Any(region.min.x, region.min.y, region.max.x, region.max.y))
			return Occupancy::Empty;
		// a bridge can be over ground in another chunk
		for (const auto* feature : bridges_)
		{
			if (feature->max.x + margin_ < region.min.x || feature->min.x - margin_ > region.max.x || feature->max.y + margin_ < region.min.y ||
				feature->min.y - margin_ > region.max.y)
				continue;
			double a = GroundUnder(feature->points.front().x, feature->points.front().y);
			double b = GroundUnder(feature->points.back().x, feature->points.back().y);
			double low = std::min(a, b) - settings_.deck, high = std::max(a, b) + settings_.lift + settings_.rise;
			if (high >= region.min.z && low < region.max.z)
				return Occupancy::Maybe;
		}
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
			if (request.detail > 0 && width < std::ldexp(settings_.farWidth, request.detail - 1))
				continue;
			double lift = std::ldexp(settings_.lift, request.detail);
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
			double startZ = GroundUnder(along.front().x, along.front().y, request.detail);
			double endZ = GroundUnder(along.back().x, along.back().y, request.detail);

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
					at.z = (bridge ? startZ + (endZ - startZ) * (total > 0.0 ? distance[i] / total : 0.0) + RiseAt(distance[i], total)
								   : GroundUnder(at.x, at.y, request.detail)) +
						lift;
					MeshVertex vertex;
					vertex.position = at;
					vertex.texture[0] = settings_.u.At(at);
					vertex.texture[1] = settings_.v.At(at);
					out->push_back(static_cast<std::uint32_t>(mesh.vertices.size()));
					mesh.vertices.push_back(vertex);
				}
			}
			// clockwise seen from above
			for (std::size_t i = 0; i + 1 < along.size(); ++i)
				AddQuad(mesh, box, {left[i], left[i + 1], right[i + 1], right[i]}, material);
			if (bridge)
				AddBridge(mesh, box, along, distance, left, right, material, request.detail);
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
		made.bridgeMaterial = std::string(settings.Get("bridgematerial").value_or(""));
		made.deck = settings.Number("deck").value_or(made.deck);
		made.pierSpacing = settings.Number("piers").value_or(made.pierSpacing);
		made.pierWidth = settings.Number("pierwidth").value_or(made.pierWidth);
		made.rise = settings.Number("rise").value_or(made.rise);
		if (!(made.deck >= 0.0) || !(made.pierSpacing >= 0.0) || !(made.rise >= 0.0) || !(made.pierWidth > 0.0))
			return std::unexpected("deck, piers and rise can't be below 0, and pierwidth must be more than 0");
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
