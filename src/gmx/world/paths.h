#pragma once

#include "gmx/world/features.h"
#include "gmx/world/generator_registry.h"
#include "gmx/world/ground.h"

#include <string>
#include <vector>

namespace gmx::world
{
	/// "paths": a ribbon along each line of a features file, its width wide, on the ground of the layers it reads and lifted
	/// a little off it: roads, runways. A bridge runs from its first point's ground to its last's instead, rising up to
	/// rise in the middle, a deck thick, on piers down to the ground. Each style is drawn with its material. A triangle
	/// goes in the chunk its middle is in. Past full detail, only lines at least farwidth wide, twice that a detail step
	/// further, lifted twice as far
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
			/// A bridge's sides, underside and piers. The line's own material without
			std::string bridgeMaterial;
			double deck = 48.0;
			/// Apart along a bridge. None at 0
			double pierSpacing = 1200.0;
			double pierWidth = 96.0;
			/// How far a bridge's middle rises over the straight line between its ends, no steeper than 6% on the way
			double rise = 0.0;
			TextureAxis u;
			TextureAxis v{{0.0, -1.0, 0.0}};
		};

		PathsGenerator(Settings settings, std::vector<Feature> features, std::vector<const Generator*> ground);

		Occupancy OccupancyIn(const partition::Bounds& region) const override;
		void Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
			ChunkContent& content) const override;

	private:
		/// The read layers' mesh at a detail
		double GroundUnder(double x, double y, int detail = 0) const;
		/// Over the straight line, a distance along a bridge total long
		double RiseAt(double distance, double total) const;
		void AddBridge(TriangleMesh& mesh, const partition::Bounds& box, const std::vector<math::Vector3d>& along,
			const std::vector<double>& distance, const std::vector<std::uint32_t>& left, const std::vector<std::uint32_t>& right,
			std::uint32_t topMaterial, int detail) const;

		Settings settings_;
		FeatureGrid grid_;
		/// In grid_
		std::vector<const Feature*> bridges_;
		/// Half the widest path
		double margin_ = 0.0;
		std::vector<const Generator*> ground_;
	};

	/// file (a features file in the map's pakfile), materials ("a;b;c", by style) and reads, and optionally lift, step,
	/// farwidth, uaxis, vaxis, bridgematerial, deck, piers (their spacing), pierwidth and rise
	std::expected<std::unique_ptr<Generator>, std::string> MakePathsGenerator(const KeyValues& settings, const GeneratorContext& context);
}
