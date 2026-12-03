#pragma once

#include "gmx/world/generator_registry.h"
#include "gmx/world/ground.h"
#include "gmx/world/noise_ground.h"

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

// A heightmap file: "GMXH", version 1, the samples across and up (uint32 each), the units between samples, the world
// x and y of the first sample and the units a stored step is (doubles), then int16 heights, rows from south to north,
// each from west to east. Little endian
//
// A blend map, beside a heightmap: "GMXW", version 1, the samples across and up (uint32 each), the units between
// samples and the world x and y of the first sample (doubles), then four uint8 weights a sample, the four textures of a
// four-way blend material, rows from south to north, each from west to east

namespace gmx::world
{
	struct Heightmap
	{
		std::uint32_t columns = 0;
		std::uint32_t rows = 0;
		double spacing = 1.0;
		double originX = 0.0;
		double originY = 0.0;
		double scale = 1.0;
		std::vector<std::int16_t> heights;

		/// Between the samples around a point, the edge's past them
		double At(double x, double y) const;
	};

	std::expected<Heightmap, std::string> ParseHeightmap(std::span<const std::uint8_t> bytes);

	struct BlendMap
	{
		std::uint32_t columns = 0;
		std::uint32_t rows = 0;
		double spacing = 1.0;
		double originX = 0.0;
		double originY = 0.0;
		std::vector<std::array<std::uint8_t, 4>> weights;

		/// Between the samples around a point, the edge's past them
		std::array<std::uint8_t, 4> At(double x, double y) const;
	};

	std::expected<BlendMap, std::string> ParseBlendMap(std::span<const std::uint8_t> bytes);

	/// "heightmap": ground from a heightmap the map ships in its pakfile, a triangle mesh over a square grid as "noise"
	/// makes, with fractal noise added for the detail between the heightmap's samples. A blend map, when it has one, gives
	/// a four-way blend material its weights
	class HeightmapGenerator final : public Generator
	{
	public:
		struct Settings
		{
			/// Between grid points at full detail
			double spacing = 256.0;
			std::string material;
			/// For the ground all below lowheight, as a beach or a sea floor. None without
			std::string low;
			double lowHeight = 0.0;
			TextureAxis u;
			TextureAxis v{{0.0, -1.0, 0.0}};
			/// The added noise, its height the ground's offset. None without
			std::optional<NoiseGenerator::Settings> detail;
		};

		HeightmapGenerator(Settings settings, Heightmap heightmap, std::optional<BlendMap> blend = std::nullopt);

		Occupancy OccupancyIn(const partition::Bounds& region) const override;
		void Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
			ChunkContent& content) const override;

		/// Without stamps
		double HeightAt(double x, double y) const;
		std::optional<double> GroundAt(double x, double y) const override { return HeightAt(x, y); }
		std::optional<double> SurfaceAt(double x, double y, int detail) const override;

	private:
		Settings settings_;
		Heightmap heightmap_;
		std::optional<NoiseGenerator> detail_;
		std::optional<BlendMap> blend_;
		double lowest_ = 0.0;
		double highest_ = 0.0;
	};

	/// file (in the map's pakfile) and material, and optionally blendfile (a blend map in the pakfile), spacing, uaxis,
	/// vaxis, lowmaterial and lowheight, and detail noise: detailamplitude, detailwavelength, detailoctaves, detailseed
	std::expected<std::unique_ptr<Generator>, std::string> MakeHeightmapGenerator(const KeyValues& settings, const GeneratorContext& context);
}
