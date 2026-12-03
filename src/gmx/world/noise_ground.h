#pragma once

#include "gmx/world/generator_registry.h"
#include "gmx/world/ground.h"

#include <cstdint>
#include <string>

namespace gmx::world
{
	/// "noise": rolling ground from fractal noise, a triangle mesh over a square grid. A grid cell goes in the chunk its
	/// lowest corner is in. Cells under other layers' clear stamps are left out, and flatten stamps set the heights in them
	class NoiseGenerator final : public Generator
	{
	public:
		struct Settings
		{
			/// Of the ground without noise
			double height = 0.0;
			/// Of the largest hills, up and down
			double amplitude = 2048.0;
			/// Across the largest hills
			double wavelength = 32768.0;
			/// Each half as high and half as wide as the one before
			int octaves = 6;
			/// Between grid points at full detail
			double spacing = 128.0;
			std::uint64_t seed = 0;
			std::string material;
			TextureAxis u;
			TextureAxis v{{0.0, -1.0, 0.0}};
		};

		explicit NoiseGenerator(Settings settings);

		Occupancy OccupancyIn(const partition::Bounds& region) const override;
		void Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
			ChunkContent& content) const override;

		/// Without stamps
		double HeightAt(double x, double y) const;
		std::optional<double> GroundAt(double x, double y) const override { return HeightAt(x, y); }
		std::optional<double> SurfaceAt(double x, double y, int detail) const override;

	private:
		Settings settings_;
		/// How far the noise can go from height
		double reach_ = 0.0;
	};

	/// material, and optionally height, amplitude, wavelength, octaves, spacing, seed, uaxis and vaxis
	std::expected<std::unique_ptr<Generator>, std::string> MakeNoiseGenerator(const KeyValues& settings, const GeneratorContext&);
}
