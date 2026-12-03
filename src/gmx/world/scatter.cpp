#include "gmx/world/scatter.h"

#include "gmx/world/keyvalue_text.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <numbers>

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
		if (request.detail > 0 || totalWeight_ <= 0.0)
			return;
		double flattest = std::cos(settings_.maxSlope * std::numbers::pi / 180.0);
		for (std::size_t r = 0; r < reads_.size(); ++r)
		{
			const auto* ground = reads.Of(reads_[r]);
			if (!ground)
				continue;
			const auto& mesh = ground->mesh;
			for (std::size_t t = 0; t < mesh.triangles.size(); ++t)
			{
				const auto& triangle = mesh.triangles[t];
				const auto& a = mesh.vertices[triangle.vertices[0]].position;
				const auto& b = mesh.vertices[triangle.vertices[1]].position;
				const auto& c = mesh.vertices[triangle.vertices[2]].position;
				auto normal = TriangleNormal(mesh, triangle);
				if (normal.z < flattest)
					continue;
				double area = math::Length(math::Cross(b - a, c - a)) * 0.5;
				// seeded by the triangle's first corner: the same props whichever chunk asks
				auto key = Mix(Mix(settings_.seed, std::bit_cast<std::uint64_t>(a.x)), Mix(std::bit_cast<std::uint64_t>(a.y),
					std::bit_cast<std::uint64_t>(a.z) + r));
				Random random(key);
				double expected = area * settings_.density / 1.0e6;
				auto count = static_cast<int>(expected);
				if (random.Unit() < expected - count)
					++count;
				for (int i = 0; i < count; ++i)
				{
					// uniform in the triangle
					double u = random.Unit();
					double v = random.Unit();
					if (u + v > 1.0)
					{
						u = 1.0 - u;
						v = 1.0 - v;
					}
					auto at = a + (b - a) * u + (c - a) * v;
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
					if (cleared)
						continue;
					at.z -= settings_.sink * scale;
					content.props.push_back({model->name, at, {0.0f, static_cast<float>(yaw), 0.0f}, static_cast<float>(scale), settings_.skin,
						settings_.fadeMin, settings_.fadeMax});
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
		std::vector<std::string> names;
		for (auto read : reads)
			names.emplace_back(read);
		return std::make_unique<ScatterGenerator>(std::move(made), std::move(names), context.reads);
	}
}
