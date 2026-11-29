#pragma once

#include "gmx/world/generator_registry.h"
#include "gmx/world/ground.h"

#include <string>

namespace gmx::world
{
	/// Solid below one height, everywhere
	class FlatGround final : public Ground
	{
	public:
		explicit FlatGround(GroundSurface surface) : surface_(std::move(surface)) {}

		GroundHit Trace(const math::Vector3d& start, const math::Vector3d& delta, const math::Vector3d& extents) const override;
		bool Solid(const math::Vector3d& point) const override;
		std::optional<GroundSurface> SurfaceIn(const math::Vector3d& lo, const math::Vector3d& hi) const override;

		const GroundSurface& Surface() const { return surface_; }

	private:
		GroundSurface surface_;
	};

	/// "flat": ground at one height, minus other layers' clear stamps and down to their flatten stamps
	class FlatGenerator final : public Generator
	{
	public:
		explicit FlatGenerator(GroundSurface surface) : ground_(std::move(surface)) {}

		Occupancy OccupancyIn(const partition::Bounds& region) const override;
		void Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
			ChunkContent& content) const override;
		const Ground* AsGround() const override { return &ground_; }

	private:
		FlatGround ground_;
	};

	/// height, material, and optionally surfaceprop, uaxis and vaxis
	std::expected<std::unique_ptr<Generator>, std::string> MakeFlatGenerator(const KeyValues& settings, const GeneratorContext&);
}
