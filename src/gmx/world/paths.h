#pragma once

#include "gmx/world/features.h"
#include "gmx/world/generator_registry.h"
#include "gmx/world/ground.h"

#include <string>
#include <vector>

namespace gmx::world
{
	/// "paths": a ribbon along each line of a features file, its width wide, on the ground of the layers it reads and lifted
	/// a little off it: roads, runways. A bridge runs straight from its first point's ground to its last's instead. Each
	/// style is drawn with its material. A triangle goes in the chunk its middle is in. Past full detail, only lines at
	/// least farwidth wide
	class PathsGenerator final : public Generator
	{
	public:
		struct Settings
		{
			/// By style
			std::vector<std::string> materials;
			/// Above the ground
			double lift = 6.0;
			/// Along a line between the points laid on the ground
			double step = 128.0;
			double farWidth = 1024.0;
			TextureAxis u;
			TextureAxis v{{0.0, -1.0, 0.0}};
		};

		PathsGenerator(Settings settings, std::vector<Feature> features, std::vector<const Generator*> ground);

		Occupancy OccupancyIn(const partition::Bounds& region) const override;
		void Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
			ChunkContent& content) const override;

	private:
		double GroundUnder(double x, double y) const;

		Settings settings_;
		FeatureGrid grid_;
		std::vector<const Generator*> ground_;
	};

	/// file (a features file in the map's pakfile), materials ("a;b;c", by style) and reads, and optionally lift, step,
	/// farwidth, uaxis and vaxis
	std::expected<std::unique_ptr<Generator>, std::string> MakePathsGenerator(const KeyValues& settings, const GeneratorContext& context);
}
