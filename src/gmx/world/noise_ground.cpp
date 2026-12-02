#include "gmx/world/noise_ground.h"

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
		/// Texels: whole repeats of any power-of-two texture up to this size
		constexpr double TexturePeriod = 16384.0;

		std::uint64_t Mix(std::uint64_t x)
		{
			// splitmix64's finaliser
			x ^= x >> 30;
			x *= 0xbf58476d1ce4e5b9ull;
			x ^= x >> 27;
			x *= 0x94d049bb133111ebull;
			x ^= x >> 31;
			return x;
		}

		/// A unit gradient for a lattice point
		std::pair<double, double> Gradient(std::int64_t x, std::int64_t y, std::uint64_t seed)
		{
			auto hash = Mix(seed ^ Mix(static_cast<std::uint64_t>(x) ^ Mix(static_cast<std::uint64_t>(y) + 0x9e3779b97f4a7c15ull)));
			double angle = static_cast<double>(hash >> 11) * (2.0 * std::numbers::pi / 9007199254740992.0);
			return {std::cos(angle), std::sin(angle)};
		}

		/// Perlin's gradient noise, about -0.7 to 0.7
		double Gradient2d(double x, double y, std::uint64_t seed)
		{
			double fx = std::floor(x);
			double fy = std::floor(y);
			auto ix = static_cast<std::int64_t>(fx);
			auto iy = static_cast<std::int64_t>(fy);
			double dx = x - fx;
			double dy = y - fy;
			auto corner = [&](std::int64_t cx, std::int64_t cy) {
				auto [gx, gy] = Gradient(ix + cx, iy + cy, seed);
				return gx * (dx - static_cast<double>(cx)) + gy * (dy - static_cast<double>(cy));
			};
			auto fade = [](double t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); };
			double u = fade(dx);
			double v = fade(dy);
			double bottom = corner(0, 0) + (corner(1, 0) - corner(0, 0)) * u;
			double top = corner(0, 1) + (corner(1, 1) - corner(0, 1)) * u;
			return bottom + (top - bottom) * v;
		}

		/// The texture offset for a chunk: a whole number of periods. Texels stay small and line up across chunks
		double PeriodsBefore(double texel)
		{
			return std::floor(texel / TexturePeriod) * TexturePeriod;
		}
	}

	NoiseGenerator::NoiseGenerator(Settings settings) : settings_(std::move(settings))
	{
		double amplitude = std::abs(settings_.amplitude);
		for (int octave = 0; octave < settings_.octaves; ++octave, amplitude *= 0.5)
			reach_ += amplitude;
	}

	double NoiseGenerator::HeightAt(double x, double y) const
	{
		double sum = 0.0;
		double amplitude = settings_.amplitude;
		double wavelength = settings_.wavelength;
		for (int octave = 0; octave < settings_.octaves; ++octave)
		{
			sum += amplitude * Gradient2d(x / wavelength, y / wavelength, settings_.seed + static_cast<std::uint64_t>(octave));
			amplitude *= 0.5;
			wavelength *= 0.5;
		}
		return settings_.height + sum;
	}

	Occupancy NoiseGenerator::OccupancyIn(const partition::Bounds& region) const
	{
		if (region.max.z < settings_.height - reach_ || region.min.z > settings_.height + reach_)
			return Occupancy::Empty;
		return Occupancy::Maybe;
	}

	void NoiseGenerator::Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads&,
		ChunkContent& content) const
	{
		const auto& bounds = request.bounds;
		double spacing = std::ldexp(settings_.spacing, request.detail);
		auto first = [&](double at) { return static_cast<std::int64_t>(std::ceil(at / spacing)); };
		auto firstX = first(bounds.min.x);
		auto firstY = first(bounds.min.y);
		// grid points from the first inside to the first past the far side, for the cells that start inside
		auto columns = static_cast<std::size_t>(std::max<std::int64_t>(first(bounds.max.x) - firstX + 1, 0));
		auto rows = static_cast<std::size_t>(std::max<std::int64_t>(first(bounds.max.y) - firstY + 1, 0));
		if (columns < 2 || rows < 2)
			return;

		std::vector<double> heights(columns * rows);
		for (std::size_t j = 0; j < rows; ++j)
		{
			for (std::size_t i = 0; i < columns; ++i)
			{
				double x = static_cast<double>(firstX + static_cast<std::int64_t>(i)) * spacing;
				double y = static_cast<double>(firstY + static_cast<std::int64_t>(j)) * spacing;
				double height = HeightAt(x, y);
				for (const auto& stamp : stamps)
				{
					if (stamp.kind == Stamp::Kind::Flatten && x >= stamp.region.min.x && x <= stamp.region.max.x && y >= stamp.region.min.y &&
						y <= stamp.region.max.y)
					{
						height = stamp.height;
						break;
					}
				}
				heights[j * columns + i] = height;
			}
		}

		auto& mesh = content.mesh;
		auto material = mesh.Material(settings_.material);
		double uShift = PeriodsBefore(settings_.u.At(bounds.min));
		double vShift = PeriodsBefore(settings_.v.At(bounds.min));
		std::vector<std::uint32_t> made(columns * rows, ~0u);
		auto vertex = [&](std::size_t i, std::size_t j) {
			auto index = j * columns + i;
			if (made[index] != ~0u)
				return made[index];
			math::Vector3d position{static_cast<double>(firstX + static_cast<std::int64_t>(i)) * spacing,
				static_cast<double>(firstY + static_cast<std::int64_t>(j)) * spacing, heights[index]};
			MeshVertex out;
			out.position = position;
			out.texture[0] = static_cast<float>(settings_.u.At(position) - uShift);
			out.texture[1] = static_cast<float>(settings_.v.At(position) - vShift);
			made[index] = static_cast<std::uint32_t>(mesh.vertices.size());
			mesh.vertices.push_back(out);
			return made[index];
		};

		for (std::size_t j = 0; j + 1 < rows; ++j)
		{
			for (std::size_t i = 0; i + 1 < columns; ++i)
			{
				double x = static_cast<double>(firstX + static_cast<std::int64_t>(i)) * spacing;
				double y = static_cast<double>(firstY + static_cast<std::int64_t>(j)) * spacing;
				if (x >= bounds.max.x || y >= bounds.max.y)
					continue;
				double corners[4] = {heights[j * columns + i], heights[j * columns + i + 1], heights[(j + 1) * columns + i + 1],
					heights[(j + 1) * columns + i]};
				double lowest = *std::min_element(std::begin(corners), std::end(corners));
				if (lowest < bounds.min.z || lowest >= bounds.max.z)
					continue;
				math::Vector3d middle{x + spacing * 0.5, y + spacing * 0.5, (corners[0] + corners[1] + corners[2] + corners[3]) * 0.25};
				bool cleared = std::ranges::any_of(stamps, [&](const Stamp& stamp) {
					return stamp.kind == Stamp::Kind::Clear && middle.x >= stamp.region.min.x && middle.x <= stamp.region.max.x &&
						middle.y >= stamp.region.min.y && middle.y <= stamp.region.max.y && middle.z >= stamp.region.min.z &&
						middle.z <= stamp.region.max.z;
				});
				if (cleared)
					continue;
				auto a = vertex(i, j);
				auto b = vertex(i + 1, j);
				auto c = vertex(i + 1, j + 1);
				auto d = vertex(i, j + 1);
				// clockwise seen from above
				mesh.triangles.push_back({{a, c, b}, material});
				mesh.triangles.push_back({{a, d, c}, material});
			}
		}
	}

	std::expected<std::unique_ptr<Generator>, std::string> MakeNoiseGenerator(const KeyValues& settings, const GeneratorContext&)
	{
		NoiseGenerator::Settings made;
		auto material = settings.Get("material");
		if (!material || material->empty())
			return std::unexpected("needs a material");
		made.material = std::string(*material);
		for (auto [key, value] : {std::pair{"height", &made.height}, std::pair{"amplitude", &made.amplitude},
				 std::pair{"wavelength", &made.wavelength}, std::pair{"spacing", &made.spacing}})
		{
			if (auto number = settings.Number(key))
				*value = *number;
			else if (settings.Get(key))
				return std::unexpected(std::format("{} \"{}\" isn't a number", key, *settings.Get(key)));
		}
		if (made.wavelength <= 0.0)
			return std::unexpected("wavelength must be above 0");
		if (made.spacing < 1.0)
			return std::unexpected("spacing must be 1 or more");
		if (auto octaves = settings.Number("octaves"))
		{
			if (*octaves < 1.0 || *octaves > 16.0 || *octaves != std::floor(*octaves))
				return std::unexpected(std::format("octaves {} isn't a whole number from 1 to 16", *octaves));
			made.octaves = static_cast<int>(*octaves);
		}
		if (auto text = settings.Get("seed"))
		{
			auto [end, error] = std::from_chars(text->data(), text->data() + text->size(), made.seed);
			if (error != std::errc{} || end != text->data() + text->size())
				return std::unexpected(std::format("seed \"{}\" isn't a whole number from 0 to 2^64 - 1", *text));
		}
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
		return std::make_unique<NoiseGenerator>(std::move(made));
	}
}
