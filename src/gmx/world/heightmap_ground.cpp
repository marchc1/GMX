#include "gmx/world/heightmap_ground.h"

#include "gmx/world/grid_ground.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <functional>

namespace gmx::world
{
	namespace
	{
		constexpr std::uint32_t Magic = 0x48584d47;
		constexpr std::uint32_t Version = 1;
		constexpr std::size_t HeaderSize = 48;
		constexpr std::uint32_t BlendMagic = 0x57584d47;
		constexpr std::size_t BlendHeaderSize = 40;

		template <class T>
		T Read(std::span<const std::uint8_t> bytes, std::size_t at)
		{
			T value;
			std::memcpy(&value, bytes.data() + at, sizeof(T));
			return value;
		}
	}

	double Heightmap::At(double x, double y) const
	{
		if (columns == 0 || rows == 0)
			return 0.0;
		double fx = std::clamp((x - originX) / spacing, 0.0, static_cast<double>(columns - 1));
		double fy = std::clamp((y - originY) / spacing, 0.0, static_cast<double>(rows - 1));
		auto i = std::min(static_cast<std::uint32_t>(fx), columns - 1);
		auto j = std::min(static_cast<std::uint32_t>(fy), rows - 1);
		auto i1 = std::min(i + 1, columns - 1);
		auto j1 = std::min(j + 1, rows - 1);
		double tx = fx - i, ty = fy - j;
		auto h = [&](std::uint32_t a, std::uint32_t b) { return static_cast<double>(heights[static_cast<std::size_t>(b) * columns + a]); };
		double bottom = h(i, j) + (h(i1, j) - h(i, j)) * tx;
		double top = h(i, j1) + (h(i1, j1) - h(i, j1)) * tx;
		return (bottom + (top - bottom) * ty) * scale;
	}

	std::expected<Heightmap, std::string> ParseHeightmap(std::span<const std::uint8_t> bytes)
	{
		if (bytes.size() < HeaderSize || Read<std::uint32_t>(bytes, 0) != Magic)
			return std::unexpected("not a heightmap");
		if (Read<std::uint32_t>(bytes, 4) != Version)
			return std::unexpected(std::format("version {}, not {}", Read<std::uint32_t>(bytes, 4), Version));
		Heightmap map;
		map.columns = Read<std::uint32_t>(bytes, 8);
		map.rows = Read<std::uint32_t>(bytes, 12);
		map.spacing = Read<double>(bytes, 16);
		map.originX = Read<double>(bytes, 24);
		map.originY = Read<double>(bytes, 32);
		map.scale = Read<double>(bytes, 40);
		auto samples = static_cast<std::size_t>(map.columns) * map.rows;
		if (map.columns < 2 || map.rows < 2 || !(map.spacing > 0.0) || bytes.size() != HeaderSize + samples * 2)
			return std::unexpected("its size doesn't match its header");
		map.heights.resize(samples);
		std::memcpy(map.heights.data(), bytes.data() + HeaderSize, samples * 2);
		return map;
	}

	std::array<std::uint8_t, 4> BlendMap::At(double x, double y) const
	{
		if (columns == 0 || rows == 0)
			return {255, 0, 0, 0};
		double fx = std::clamp((x - originX) / spacing, 0.0, static_cast<double>(columns - 1));
		double fy = std::clamp((y - originY) / spacing, 0.0, static_cast<double>(rows - 1));
		auto i = std::min(static_cast<std::uint32_t>(fx), columns - 1);
		auto j = std::min(static_cast<std::uint32_t>(fy), rows - 1);
		auto i1 = std::min(i + 1, columns - 1);
		auto j1 = std::min(j + 1, rows - 1);
		double tx = fx - i, ty = fy - j;
		std::array<std::uint8_t, 4> out{};
		for (std::size_t k = 0; k < 4; ++k)
		{
			auto w = [&](std::uint32_t a, std::uint32_t b) { return static_cast<double>(weights[static_cast<std::size_t>(b) * columns + a][k]); };
			double bottom = w(i, j) + (w(i1, j) - w(i, j)) * tx;
			double top = w(i, j1) + (w(i1, j1) - w(i, j1)) * tx;
			out[k] = static_cast<std::uint8_t>(std::lround(bottom + (top - bottom) * ty));
		}
		return out;
	}

	std::expected<BlendMap, std::string> ParseBlendMap(std::span<const std::uint8_t> bytes)
	{
		if (bytes.size() < BlendHeaderSize || Read<std::uint32_t>(bytes, 0) != BlendMagic)
			return std::unexpected("not a blend map");
		if (Read<std::uint32_t>(bytes, 4) != Version)
			return std::unexpected(std::format("version {}, not {}", Read<std::uint32_t>(bytes, 4), Version));
		BlendMap map;
		map.columns = Read<std::uint32_t>(bytes, 8);
		map.rows = Read<std::uint32_t>(bytes, 12);
		map.spacing = Read<double>(bytes, 16);
		map.originX = Read<double>(bytes, 24);
		map.originY = Read<double>(bytes, 32);
		auto samples = static_cast<std::size_t>(map.columns) * map.rows;
		if (map.columns < 2 || map.rows < 2 || !(map.spacing > 0.0) || bytes.size() != BlendHeaderSize + samples * 4)
			return std::unexpected("its size doesn't match its header");
		map.weights.resize(samples);
		std::memcpy(map.weights.data(), bytes.data() + BlendHeaderSize, samples * 4);
		return map;
	}

	HeightmapGenerator::HeightmapGenerator(Settings settings, Heightmap heightmap, std::optional<BlendMap> blend)
		: settings_(std::move(settings)), heightmap_(std::move(heightmap)), blend_(std::move(blend))
	{
		auto [low, high] = std::ranges::minmax(heightmap_.heights);
		lowest_ = std::min(low * heightmap_.scale, high * heightmap_.scale);
		highest_ = std::max(low * heightmap_.scale, high * heightmap_.scale);
		if (settings_.detail)
		{
			detail_.emplace(*settings_.detail);
			double reach = 0.0, amplitude = std::abs(settings_.detail->amplitude);
			for (int octave = 0; octave < settings_.detail->octaves; ++octave, amplitude *= 0.5)
				reach += amplitude;
			lowest_ += settings_.detail->height - reach;
			highest_ += settings_.detail->height + reach;
		}
	}

	double HeightmapGenerator::HeightAt(double x, double y) const
	{
		return heightmap_.At(x, y) + (detail_ ? detail_->HeightAt(x, y) : 0.0);
	}

	Occupancy HeightmapGenerator::OccupancyIn(const partition::Bounds& region) const
	{
		if (region.max.z < lowest_ || region.min.z > highest_)
			return Occupancy::Empty;
		return Occupancy::Maybe;
	}

	std::optional<double> HeightmapGenerator::SurfaceAt(double x, double y, int detail) const
	{
		return GridSurfaceAt(x, y, settings_.spacing, detail, [this](double px, double py) { return HeightAt(px, py); });
	}

	void HeightmapGenerator::Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads&, ChunkContent& content) const
	{
		GridGround(request, stamps, settings_.spacing, settings_.material, settings_.u, settings_.v,
			[this](double x, double y) { return HeightAt(x, y); }, content, settings_.low, settings_.lowHeight,
			blend_ ? std::function<std::array<std::uint8_t, 4>(double, double)>([this](double x, double y) { return blend_->At(x, y); })
				   : std::function<std::array<std::uint8_t, 4>(double, double)>{});
	}

	std::expected<std::unique_ptr<Generator>, std::string> MakeHeightmapGenerator(const KeyValues& settings, const GeneratorContext& context)
	{
		HeightmapGenerator::Settings made;
		auto file = settings.Get("file");
		if (!file || file->empty())
			return std::unexpected("needs a file");
		auto material = settings.Get("material");
		if (!material || material->empty())
			return std::unexpected("needs a material");
		made.material = std::string(*material);
		made.low = std::string(settings.Get("lowmaterial").value_or(""));
		made.lowHeight = settings.Number("lowheight").value_or(0.0);
		if (auto spacing = settings.Number("spacing"))
			made.spacing = *spacing;
		if (made.spacing < 1.0)
			return std::unexpected("spacing must be 1 or more");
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
		if (auto amplitude = settings.Number("detailamplitude"); amplitude && *amplitude != 0.0)
		{
			NoiseGenerator::Settings detail;
			detail.amplitude = *amplitude;
			detail.wavelength = settings.Number("detailwavelength").value_or(4096.0);
			detail.octaves = static_cast<int>(settings.Number("detailoctaves").value_or(4.0));
			if (!(detail.wavelength > 0.0) || detail.octaves < 1 || detail.octaves > 16)
				return std::unexpected("detailwavelength must be above 0 and detailoctaves from 1 to 16");
			if (auto text = settings.Get("detailseed"))
			{
				auto [end, error] = std::from_chars(text->data(), text->data() + text->size(), detail.seed);
				if (error != std::errc{} || end != text->data() + text->size())
					return std::unexpected(std::format("detailseed \"{}\" isn't a whole number from 0 to 2^64 - 1", *text));
			}
			made.detail = detail;
		}
		if (!context.mapFile)
			return std::unexpected("the map's files can't be read here");
		auto bytes = context.mapFile(*file);
		if (!bytes)
			return std::unexpected(std::format("the map has no {}", *file));
		auto heightmap = ParseHeightmap(*bytes);
		if (!heightmap)
			return std::unexpected(std::format("{}: {}", *file, heightmap.error()));
		std::optional<BlendMap> blend;
		if (auto blendFile = settings.Get("blendfile"); blendFile && !blendFile->empty())
		{
			auto blendBytes = context.mapFile(*blendFile);
			if (!blendBytes)
				return std::unexpected(std::format("the map has no {}", *blendFile));
			auto parsed = ParseBlendMap(*blendBytes);
			if (!parsed)
				return std::unexpected(std::format("{}: {}", *blendFile, parsed.error()));
			blend = std::move(*parsed);
		}
		return std::make_unique<HeightmapGenerator>(std::move(made), std::move(*heightmap), std::move(blend));
	}
}
