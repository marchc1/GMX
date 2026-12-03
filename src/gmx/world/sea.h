#pragma once

#include "gmx/world/generator_registry.h"
#include "gmx/world/ground.h"

#include <string>

namespace gmx::world
{
	/// "sea": water everywhere from its height down to its floor, a water brush in each chunk it reaches, drawn from above
	/// with its material and from below with its underside. Under other layers' clear stamps there's none. It doesn't
	/// stop at the ground: what's under the ground is water too
	class SeaGenerator final : public Generator
	{
	public:
		struct Settings
		{
			/// Its surface's height
			double height = 0.0;
			/// How far down it goes
			double depth = 8192.0;
			std::string material;
			std::string underside;
			TextureAxis u;
			TextureAxis v{{0.0, -1.0, 0.0}};
		};

		explicit SeaGenerator(Settings settings) : settings_(std::move(settings)) {}

		Occupancy OccupancyIn(const partition::Bounds& region) const override;
		void Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
			ChunkContent& content) const override;

	private:
		Settings settings_;
	};

	/// material, and optionally underside, height, depth, uaxis and vaxis
	std::expected<std::unique_ptr<Generator>, std::string> MakeSeaGenerator(const KeyValues& settings, const GeneratorContext&);
}
