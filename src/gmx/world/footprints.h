#pragma once

#include "gmx/world/features.h"
#include "gmx/world/generator_registry.h"

#include <array>
#include <span>
#include <string>
#include <vector>

namespace gmx::world
{
	/// "footprints": a building on each outline of a features file: walls up from a little under the lowest ground of the
	/// layers it reads to its size over the highest, and a flat roof. Each style's walls are drawn with one of its
	/// materials, picked by where the building is, their textures starting at the lowest ground so storeys line up. A
	/// building goes in the chunk its outline's middle is in, at its foot. Past full detail, only those at least farArea in
	/// area, four times that a detail step further
	class FootprintsGenerator final : public Generator
	{
	public:
		struct Settings
		{
			/// By style, each one or more to pick from
			std::vector<std::vector<std::string>> walls;
			std::string roof;
			/// Instead past full detail, where the walls' and roof's own would be too fine to see. The same without
			std::vector<std::vector<std::string>> farWalls;
			std::string farRoof;
			/// Into the ground
			double sink = 16.0;
			double farArea = 1.0e6;
		};

		FootprintsGenerator(Settings settings, std::vector<Feature> features, std::vector<const Generator*> ground);

		Occupancy OccupancyIn(const partition::Bounds& region) const override;
		void Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
			ChunkContent& content) const override;

	private:
		/// The read layers' mesh at a detail
		double GroundUnder(double x, double y, int detail = 0) const;

		Settings settings_;
		FeatureGrid grid_;
		std::vector<const Generator*> ground_;
	};

	/// file (a features file in the map's pakfile), walls ("a;b,c;d", by style, commas between a style's choices), roof
	/// and reads, and optionally sink, fararea, farwalls (as walls) and farroof
	std::expected<std::unique_ptr<Generator>, std::string> MakeFootprintsGenerator(const KeyValues& settings, const GeneratorContext& context);

	/// An outline cut into triangles, each three indices into it, clockwise seen from above. Ear clipping
	std::vector<std::array<std::size_t, 3>> Triangulate(std::span<const math::Vector3d> outline);
}
