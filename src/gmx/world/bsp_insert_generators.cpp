#include "gmx/world/bsp_insert_generators.h"

#include "gmx/world/boxes.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

namespace gmx::world
{
	namespace
	{
		/// Well inside int64, so index maths can't overflow
		constexpr double IndexLimit = 4.0e18;

		std::expected<math::Vector3d, std::string> VectorSetting(const KeyValues& settings, std::string_view key,
			std::optional<math::Vector3d> fallback)
		{
			auto text = settings.Get(key);
			if (!text)
			{
				if (fallback)
					return *fallback;
				return std::unexpected(std::format("needs {}", key));
			}
			auto numbers = NumbersIn(*text);
			if (numbers.size() != 3)
				return std::unexpected(std::format("{} \"{}\" isn't \"x y z\"", key, *text));
			return math::Vector3d{numbers[0], numbers[1], numbers[2]};
		}

		std::expected<int, std::string> TurnsSetting(const KeyValues& settings)
		{
			auto turns = settings.Number("turns").value_or(0.0);
			if (turns != std::floor(turns) || turns < 0.0 || turns > 3.0)
				return std::unexpected(std::format("turns {} isn't 0, 1, 2 or 3", turns));
			return static_cast<int>(turns);
		}

		std::expected<partition::Bounds, std::string> MapBounds(std::string_view map, const GeneratorContext& context)
		{
			if (map.empty())
				return std::unexpected("needs a map");
			if (!context.bspInserts)
				return std::unexpected("no insert catalog to find maps in");
			auto bounds = context.bspInserts->BoundsOf(map);
			if (!bounds)
				return std::unexpected(std::format("{}: {}", map, bounds.error()));
			return bounds;
		}

		std::int64_t ToIndex(double value)
		{
			return static_cast<std::int64_t>(std::clamp(value, -IndexLimit, IndexLimit));
		}
	}

	partition::Bounds PlacedBounds(const partition::Bounds& local, const math::Vector3d& origin, int quarterTurns)
	{
		auto box = local;
		for (int i = 0; i < quarterTurns; ++i)
		{
			// (x, y) -> (-y, x)
			partition::Bounds turned = box;
			turned.min.x = -box.max.y;
			turned.max.x = -box.min.y;
			turned.min.y = box.min.x;
			turned.max.y = box.max.x;
			box = turned;
		}
		return {box.min + origin, box.max + origin};
	}

	math::Vector3d QuarterTurned(const math::Vector3d& v, int quarterTurns)
	{
		switch (((quarterTurns % 4) + 4) % 4)
		{
		case 1:
			return {-v.y, v.x, v.z};
		case 2:
			return {-v.x, -v.y, v.z};
		case 3:
			return {v.y, -v.x, v.z};
		default:
			return v;
		}
	}

	BspInsertGenerator::BspInsertGenerator(std::string map, math::Vector3d origin, int quarterTurns, const partition::Bounds& local,
		bool clear)
		: clear_(clear)
	{
		placement_.map = std::move(map);
		placement_.origin = origin;
		placement_.quarterTurns = quarterTurns;
		placement_.bounds = PlacedBounds(local, origin, quarterTurns);
	}

	Occupancy BspInsertGenerator::OccupancyIn(const partition::Bounds& region) const
	{
		return OverlapsInside(region, placement_.bounds) ? Occupancy::Maybe : Occupancy::Empty;
	}

	void BspInsertGenerator::StampsIn(const ChunkRequest& request, std::vector<Stamp>& stamps) const
	{
		if (clear_ && OverlapsInside(request.bounds, placement_.bounds))
			stamps.push_back({Stamp::Kind::Clear, placement_.bounds});
	}

	void BspInsertGenerator::Generate(const ChunkRequest& request, std::span<const Stamp>, const LayerReads&, ChunkContent& content) const
	{
		if (OverlapsInside(request.bounds, placement_.bounds))
			content.bspInserts.push_back(placement_);
	}

	BspInsertGridGenerator::BspInsertGridGenerator(Settings settings, const partition::Bounds& local)
		: settings_(std::move(settings)), turned_(PlacedBounds(local, settings_.origin, settings_.quarterTurns))
	{
	}

	std::optional<BspInsertGridGenerator::Range> BspInsertGridGenerator::CellsIn(const partition::Bounds& region) const
	{
		Range range;
		for (std::size_t axis = 0; axis < 3; ++axis)
		{
			double step = settings_.spacing[axis];
			auto count = settings_.count[axis];
			std::int64_t first = 0;
			std::int64_t last = 0;
			if (count == 1)
			{
				if (turned_.min[axis] >= region.max[axis] || turned_.max[axis] <= region.min[axis])
					return std::nullopt;
			}
			else
			{
				// cell i overlaps when min + i * step < region max and max + i * step > region min
				first = ToIndex(std::floor((region.min[axis] - turned_.max[axis]) / step)) + 1;
				last = ToIndex(std::ceil((region.max[axis] - turned_.min[axis]) / step)) - 1;
				if (count > 0)
				{
					first = std::max<std::int64_t>(first, 0);
					last = std::min<std::int64_t>(last, count - 1);
				}
				if (first > last)
					return std::nullopt;
			}
			range.first[axis] = first;
			range.last[axis] = last;
		}
		return range;
	}

	BspInsertPlacement BspInsertGridGenerator::At(std::int64_t x, std::int64_t y, std::int64_t z) const
	{
		BspInsertPlacement placement;
		placement.id = std::format("{},{},{}", x, y, z);
		placement.map = settings_.map;
		math::Vector3d offset{static_cast<double>(x) * settings_.spacing.x, static_cast<double>(y) * settings_.spacing.y,
			static_cast<double>(z) * settings_.spacing.z};
		placement.origin = settings_.origin + offset;
		placement.quarterTurns = settings_.quarterTurns;
		placement.bounds = {turned_.min + offset, turned_.max + offset};
		return placement;
	}

	Occupancy BspInsertGridGenerator::OccupancyIn(const partition::Bounds& region) const
	{
		return CellsIn(region) ? Occupancy::Maybe : Occupancy::Empty;
	}

	void BspInsertGridGenerator::StampsIn(const ChunkRequest& request, std::vector<Stamp>& stamps) const
	{
		auto cells = CellsIn(request.bounds);
		if (!cells)
			return;
		for (auto x = cells->first[0]; x <= cells->last[0]; ++x)
			for (auto y = cells->first[1]; y <= cells->last[1]; ++y)
				for (auto z = cells->first[2]; z <= cells->last[2]; ++z)
					stamps.push_back({Stamp::Kind::Clear, At(x, y, z).bounds});
	}

	void BspInsertGridGenerator::Generate(const ChunkRequest& request, std::span<const Stamp>, const LayerReads&,
		ChunkContent& content) const
	{
		auto cells = CellsIn(request.bounds);
		if (!cells)
			return;
		for (auto x = cells->first[0]; x <= cells->last[0]; ++x)
			for (auto y = cells->first[1]; y <= cells->last[1]; ++y)
				for (auto z = cells->first[2]; z <= cells->last[2]; ++z)
					content.bspInserts.push_back(At(x, y, z));
	}

	std::expected<std::unique_ptr<Generator>, std::string> MakeBspInsertGenerator(const KeyValues& settings,
		const GeneratorContext& context)
	{
		std::string map(settings.Get("map").value_or(""));
		auto local = MapBounds(map, context);
		if (!local)
			return std::unexpected(local.error());
		auto origin = VectorSetting(settings, "origin", math::Vector3d{});
		if (!origin)
			return std::unexpected(origin.error());
		auto turns = TurnsSetting(settings);
		if (!turns)
			return std::unexpected(turns.error());
		auto clear = settings.Number("clear").value_or(1.0);
		if (clear != 0.0 && clear != 1.0)
			return std::unexpected(std::format("clear {} isn't 0 or 1", clear));
		return std::make_unique<BspInsertGenerator>(std::move(map), *origin, *turns, *local, clear != 0.0);
	}

	std::expected<std::unique_ptr<Generator>, std::string> MakeBspInsertGridGenerator(const KeyValues& settings,
		const GeneratorContext& context)
	{
		BspInsertGridGenerator::Settings grid;
		grid.map = std::string(settings.Get("map").value_or(""));
		auto local = MapBounds(grid.map, context);
		if (!local)
			return std::unexpected(local.error());
		// not origin: Hammer gives every point entity one, where it shows the entity
		auto start = VectorSetting(settings, "start", math::Vector3d{});
		if (!start)
			return std::unexpected(start.error());
		grid.origin = *start;
		auto spacing = VectorSetting(settings, "spacing", std::nullopt);
		if (!spacing)
			return std::unexpected(spacing.error());
		grid.spacing = *spacing;
		auto count = VectorSetting(settings, "count", math::Vector3d{1.0, 1.0, 1.0});
		if (!count)
			return std::unexpected(count.error());
		auto turns = TurnsSetting(settings);
		if (!turns)
			return std::unexpected(turns.error());
		grid.quarterTurns = *turns;

		auto size = PlacedBounds(*local, {}, grid.quarterTurns);
		constexpr const char* Axes = "xyz";
		for (std::size_t axis = 0; axis < 3; ++axis)
		{
			double n = (*count)[axis];
			if (n != std::floor(n) || n < 0.0 || n > IndexLimit)
				return std::unexpected(std::format("count {} on {} isn't a whole number from 0 (endless) up", n, Axes[axis]));
			grid.count[axis] = static_cast<std::int64_t>(n);
			if (grid.count[axis] == 1)
				continue;
			// BSP-inserts that overlap would share their space
			double extent = size.max[axis] - size.min[axis];
			if (!(grid.spacing[axis] > 0.0 && grid.spacing[axis] >= extent))
				return std::unexpected(std::format("spacing {} on {} is less than the map's size there, {}", grid.spacing[axis],
					Axes[axis], extent));
		}
		return std::make_unique<BspInsertGridGenerator>(std::move(grid), *local);
	}
}
