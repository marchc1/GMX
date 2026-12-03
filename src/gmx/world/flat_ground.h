#pragma once

#include "gmx/world/generator_registry.h"
#include "gmx/world/ground.h"

#include <string>

namespace gmx::world
{
	/// "flat": ground at one height, minus other layers' clear stamps and down to their flatten stamps
	class FlatGenerator final : public Generator
	{
	public:
		explicit FlatGenerator(GroundSurface surface) : surface_(std::move(surface)) {}

		Occupancy OccupancyIn(const partition::Bounds& region) const override;
		std::optional<double> GroundAt(double, double) const override { return surface_.height; }
		void Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
			ChunkContent& content) const override;
	private:
		GroundSurface surface_;
	};

	/// height, material, and optionally surfaceprop, uaxis and vaxis
	std::expected<std::unique_ptr<Generator>, std::string> MakeFlatGenerator(const KeyValues& settings, const GeneratorContext&);
}
