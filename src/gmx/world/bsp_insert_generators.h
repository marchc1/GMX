#pragma once

#include "gmx/world/generator_registry.h"

#include <array>
#include <cstdint>

namespace gmx::world
{
	/// The bounds of a map's world model at origin, turned counter-clockwise by quarter turns about z
	partition::Bounds PlacedBounds(const partition::Bounds& local, const math::Vector3d& origin, int quarterTurns);

	/// v turned counter-clockwise about z, seen from above: (x, y) -> (-y, x) per turn. Negative turns go back
	math::Vector3d QuarterTurned(const math::Vector3d& v, int quarterTurns);

	/// "island": one map at origin. With clear 0 it leaves other layers' content in its bounds, as for a map's own
	/// brushwork standing on generated ground
	class BspInsertGenerator final : public Generator
	{
	public:
		BspInsertGenerator(std::string map, math::Vector3d origin, int quarterTurns, const partition::Bounds& local, bool clear = true);

		Occupancy OccupancyIn(const partition::Bounds& region) const override;
		void StampsIn(const ChunkRequest& request, std::vector<Stamp>& stamps) const override;
		void Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
			ChunkContent& content) const override;

	private:
		BspInsertPlacement placement_;
		bool clear_ = true;
	};

	/// "island_grid": one map at start + index * spacing, for indices 0 to count - 1 on each axis, or every index where
	/// count is 0
	class BspInsertGridGenerator final : public Generator
	{
	public:
		struct Settings
		{
			std::string map;
			math::Vector3d origin;
			math::Vector3d spacing;
			std::array<std::int64_t, 3> count{1, 1, 1};
			int quarterTurns = 0;
		};

		BspInsertGridGenerator(Settings settings, const partition::Bounds& local);

		Occupancy OccupancyIn(const partition::Bounds& region) const override;
		void StampsIn(const ChunkRequest& request, std::vector<Stamp>& stamps) const override;
		void Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
			ChunkContent& content) const override;

	private:
		struct Range
		{
			std::array<std::int64_t, 3> first;
			std::array<std::int64_t, 3> last;
		};

		/// The cells whose BSP-insert overlaps region, if any
		std::optional<Range> CellsIn(const partition::Bounds& region) const;
		BspInsertPlacement At(std::int64_t x, std::int64_t y, std::int64_t z) const;

		Settings settings_;
		/// The BSP-insert at the grid's origin, turned
		partition::Bounds turned_;
	};

	/// map, origin, turns, clear
	std::expected<std::unique_ptr<Generator>, std::string> MakeBspInsertGenerator(const KeyValues& settings,
		const GeneratorContext& context);

	/// map, spacing, and optionally start, count and turns
	std::expected<std::unique_ptr<Generator>, std::string> MakeBspInsertGridGenerator(const KeyValues& settings,
		const GeneratorContext& context);
}
