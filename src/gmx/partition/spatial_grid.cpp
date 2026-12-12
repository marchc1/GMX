#include "gmx/partition/spatial_grid.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <mutex>

namespace gmx::partition
{
	namespace
	{
		/// Cell coordinates stay well inside int64
		constexpr double MaxCellCoordinate = 0x1p60;

		bool Finite(const Bounds& bounds)
		{
			for (std::size_t i = 0; i < 3; ++i)
			{
				if (!std::isfinite(bounds.min[i]) || !std::isfinite(bounds.max[i]))
					return false;
			}
			return true;
		}

		Bounds Padded(const Bounds& bounds)
		{
			math::Vector3d pad{Padding, Padding, Padding};
			return {bounds.min - pad, bounds.max + pad};
		}

		Bounds ReachBetween(const math::Vector3d& from, const math::Vector3d& to, const math::Vector3d& extents)
		{
			Bounds reach;
			for (std::size_t i = 0; i < 3; ++i)
			{
				reach.min[i] = std::min(from[i], to[i]) - extents[i];
				reach.max[i] = std::max(from[i], to[i]) + extents[i];
			}
			return reach;
		}

		Bounds Reach(const Sweep& sweep)
		{
			return ReachBetween(sweep.start, sweep.start + sweep.delta, sweep.extents);
		}

		/// Same expression for both ends of neighbouring slices, so they meet exactly
		math::Vector3d PointAlong(const Sweep& sweep, std::uint64_t slice, std::uint64_t slices)
		{
			if (slice == slices)
				return sweep.start + sweep.delta;
			return sweep.start + sweep.delta * (static_cast<double>(slice) / static_cast<double>(slices));
		}

		/// Which of 65536 elements a query has seen. Queries don't nest inside the grid, so one per thread will do
		class Visited
		{
		public:
			bool Visit(Handle handle)
			{
				auto& word = bits_[handle / 64];
				auto bit = std::uint64_t{1} << (handle % 64);
				if (word & bit)
					return false;
				word |= bit;
				touched_.push_back(handle);
				return true;
			}

			void Reset()
			{
				for (auto handle : touched_)
					bits_[handle / 64] = 0;
				touched_.clear();
			}

		private:
			std::array<std::uint64_t, 65536 / 64> bits_{};
			std::vector<Handle> touched_;
		};

		Visited& ThreadVisited()
		{
			thread_local Visited visited;
			return visited;
		}
	}

	bool Overlaps(const Bounds& a, const Bounds& b)
	{
		return a.min.x <= b.max.x && a.max.x >= b.min.x && a.min.y <= b.max.y && a.max.y >= b.min.y &&
			a.min.z <= b.max.z && a.max.z >= b.min.z;
	}

	bool Contains(const Bounds& box, const math::Vector3d& point)
	{
		return point.x >= box.min.x && point.x <= box.max.x && point.y >= box.min.y && point.y <= box.max.y &&
			point.z >= box.min.z && point.z <= box.max.z;
	}

	double DistanceTo(const Bounds& box, const math::Vector3d& point)
	{
		math::Vector3d nearest{std::clamp(point.x, box.min.x, box.max.x), std::clamp(point.y, box.min.y, box.max.y),
			std::clamp(point.z, box.min.z, box.max.z)};
		return math::Length(nearest - point);
	}

	bool Touches(const Sweep& sweep, const Bounds& box)
	{
		double enter = 0.0;
		double leave = 1.0;
		for (std::size_t i = 0; i < 3; ++i)
		{
			double low = box.min[i] - sweep.extents[i];
			double high = box.max[i] + sweep.extents[i];
			double start = sweep.start[i];
			double delta = sweep.delta[i];

			// NaN anywhere touches nothing
			if (!(low <= high) || std::isnan(start) || std::isnan(delta))
				return false;

			if (delta == 0.0)
			{
				if (start < low || start > high)
					return false;
				continue;
			}

			double t0 = (low - start) / delta;
			double t1 = (high - start) / delta;
			if (t0 > t1)
				std::swap(t0, t1);
			enter = std::max(enter, t0);
			leave = std::min(leave, t1);
			if (enter > leave)
				return false;
		}
		return true;
	}

	std::size_t SpatialGrid::CellHash::operator()(const Cell& cell) const
	{
		auto mix = [](std::uint64_t value) {
			value ^= value >> 33;
			value *= 0xFF51AFD7ED558CCDull;
			value ^= value >> 33;
			return value;
		};
		auto hash = mix(static_cast<std::uint64_t>(cell.x));
		hash = mix(hash ^ static_cast<std::uint64_t>(cell.y));
		hash = mix(hash ^ static_cast<std::uint64_t>(cell.z));
		return static_cast<std::size_t>(hash);
	}

	std::uint64_t SpatialGrid::CellRange::Count() const
	{
		// negative extents turn a range inside out
		if (max.x < min.x || max.y < min.y || max.z < min.z)
			return 0;
		double count = 1.0;
		count *= static_cast<double>(max.x - min.x + 1);
		count *= static_cast<double>(max.y - min.y + 1);
		count *= static_cast<double>(max.z - min.z + 1);
		return count >= 0x1p63 ? UINT64_MAX : static_cast<std::uint64_t>(count);
	}

	SpatialGrid::SpatialGrid(ListMask clientLists)
		: clientLists_(clientLists)
		, validity_(std::make_unique<std::atomic<std::uint64_t>[]>(InvalidHandle))
	{
	}

	void SpatialGrid::Publish(Handle handle)
	{
		const auto& element = elements_[handle];
		auto value = std::uint64_t{element.generation} << 32;
		if (element.alive)
			value |= ValidAlive;
		if (element.hidden)
			value |= ValidHidden;
		validity_[handle].store(value, std::memory_order_release);
	}

	void SpatialGrid::Clear()
	{
		std::unique_lock lock(mutex_);
		for (std::size_t handle = 0; handle < elements_.size(); ++handle)
			validity_[handle].store(0, std::memory_order_release);
		elements_.clear();
		free_.clear();
		for (auto& level : cells_)
			level.clear();
		oversized_.clear();
		count_ = 0;
	}

	void* SpatialGrid::EntityOf(Handle handle) const
	{
		std::shared_lock lock(mutex_);
		if (handle >= elements_.size() || !elements_[handle].alive)
			return nullptr;
		return elements_[handle].entity;
	}

	Handle SpatialGrid::Create(void* entity)
	{
		std::unique_lock lock(mutex_);

		Handle handle;
		if (!free_.empty())
		{
			handle = free_.back();
			free_.pop_back();
		}
		else
		{
			if (elements_.size() >= InvalidHandle)
				return InvalidHandle;
			handle = static_cast<Handle>(elements_.size());
			elements_.emplace_back();
		}

		auto& element = elements_[handle];
		auto generation = element.generation + 1;
		element = Element{.entity = entity, .generation = generation, .alive = true};
		Publish(handle);
		++count_;
		return handle;
	}

	void SpatialGrid::Destroy(Handle handle)
	{
		std::unique_lock lock(mutex_);
		if (handle >= elements_.size() || !elements_[handle].alive)
			return;

		Unlink(handle);
		auto& element = elements_[handle];
		element.alive = false;
		element.entity = nullptr;
		++element.generation;
		Publish(handle);
		free_.push_back(handle);
		--count_;
	}

	void SpatialGrid::AddLists(Handle handle, ListMask lists)
	{
		std::unique_lock lock(mutex_);
		if (handle < elements_.size())
			elements_[handle].lists |= lists;
	}

	void SpatialGrid::RemoveLists(Handle handle, ListMask lists)
	{
		std::unique_lock lock(mutex_);
		if (handle < elements_.size())
			elements_[handle].lists &= ~lists;
	}

	void SpatialGrid::SetLists(Handle handle, ListMask lists)
	{
		std::unique_lock lock(mutex_);
		if (handle < elements_.size())
			elements_[handle].lists = lists;
	}

	void SpatialGrid::Move(Handle handle, const Bounds& bounds)
	{
		std::unique_lock lock(mutex_);
		if (handle >= elements_.size() || !elements_[handle].alive)
			return;

		auto trees = TreesFor(elements_[handle].lists);
		if (trees)
			SetBounds(handle, Padded(bounds), trees);
	}

	void SpatialGrid::Place(Handle handle, const Bounds& bounds)
	{
		std::unique_lock lock(mutex_);
		if (handle >= elements_.size() || !elements_[handle].alive)
			return;

		auto trees = TreesFor(elements_[handle].lists) & ~elements_[handle].trees;
		if (trees)
			SetBounds(handle, Padded(bounds), static_cast<std::uint8_t>(trees));
	}

	void SpatialGrid::SetHidden(Handle handle, bool hidden)
	{
		std::unique_lock lock(mutex_);
		if (handle < elements_.size())
		{
			elements_[handle].hidden = hidden;
			Publish(handle);
		}
	}

	bool SpatialGrid::StillValid(const Match& match) const
	{
		if (match.handle >= InvalidHandle)
			return false;
		auto value = validity_[match.handle].load(std::memory_order_acquire);
		return (value >> 32) == match.generation && (value & ValidAlive) && !(value & ValidHidden);
	}

	void SpatialGrid::QueryBox(ListMask lists, const Bounds& box, std::vector<Match>& out) const
	{
		Collect(lists, box, [&box](const Bounds& element) { return Overlaps(element, box); }, nullptr, out);
	}

	void SpatialGrid::QueryPoint(ListMask lists, const math::Vector3d& point, std::vector<Match>& out) const
	{
		Collect(lists, Bounds{point, point}, [&point](const Bounds& element) { return Contains(element, point); }, nullptr, out);
	}

	void SpatialGrid::QuerySweep(ListMask lists, const Sweep& sweep, std::vector<Match>& out) const
	{
		Collect(lists, Reach(sweep), [&sweep](const Bounds& element) { return Touches(sweep, element); }, &sweep, out);
	}

	std::size_t SpatialGrid::Count() const
	{
		std::shared_lock lock(mutex_);
		return count_;
	}

	std::uint8_t SpatialGrid::TreesFor(ListMask lists) const
	{
		std::uint8_t trees = 0;
		if (lists & clientLists_)
			trees |= InClientTree;
		if (lists & ~clientLists_)
			trees |= InServerTree;
		return trees;
	}

	std::uint8_t SpatialGrid::TreeOfQuery(ListMask lists) const
	{
		return (lists & clientLists_) ? InClientTree : InServerTree;
	}

	int SpatialGrid::LevelFor(const Bounds& bounds)
	{
		if (!Finite(bounds))
			return Oversized;

		// past where the smallest cells can count, nothing can be filed by cell
		for (std::size_t i = 0; i < 3; ++i)
		{
			if (std::abs(bounds.min[i]) / CellSizes[0] >= MaxCellCoordinate ||
				std::abs(bounds.max[i]) / CellSizes[0] >= MaxCellCoordinate)
				return Oversized;
		}

		auto size = bounds.max - bounds.min;
		for (int level = 0; level < Levels - 1; ++level)
		{
			double cell = CellSizes[level];
			if (cell > size.x && cell > size.y && cell > size.z)
				return level;
		}

		constexpr int Top = Levels - 1;
		auto range = RangeAt(Top, bounds);
		bool tooWide = range.max.x - range.min.x >= MaxTopLevelSpan || range.max.y - range.min.y >= MaxTopLevelSpan ||
			range.max.z - range.min.z >= MaxTopLevelSpan;
		return tooWide ? Oversized : Top;
	}

	SpatialGrid::CellRange SpatialGrid::RangeAt(int level, const Bounds& bounds)
	{
		double cell = CellSizes[level];
		auto index = [cell](double value) {
			return static_cast<std::int64_t>(std::floor(std::clamp(value / cell, -MaxCellCoordinate, MaxCellCoordinate)));
		};
		return {
			.min = {index(bounds.min.x), index(bounds.min.y), index(bounds.min.z)},
			.max = {index(bounds.max.x), index(bounds.max.y), index(bounds.max.z)},
		};
	}

	void SpatialGrid::Link(Handle handle)
	{
		auto& element = elements_[handle];
		element.level = LevelFor(element.bounds);
		if (element.level == Oversized)
		{
			oversized_.push_back(handle);
			return;
		}

		auto range = RangeAt(element.level, element.bounds);
		auto& cells = cells_[element.level];
		for (auto x = range.min.x; x <= range.max.x; ++x)
			for (auto y = range.min.y; y <= range.max.y; ++y)
				for (auto z = range.min.z; z <= range.max.z; ++z)
					cells[{x, y, z}].push_back(handle);
	}

	void SpatialGrid::Unlink(Handle handle)
	{
		auto& element = elements_[handle];
		auto unlinkFrom = [handle](std::vector<Handle>& list) {
			auto found = std::ranges::find(list, handle);
			if (found != list.end())
			{
				*found = list.back();
				list.pop_back();
			}
		};

		if (element.level == Oversized)
		{
			unlinkFrom(oversized_);
		}
		else if (element.level >= 0)
		{
			auto range = RangeAt(element.level, element.bounds);
			auto& cells = cells_[element.level];
			for (auto x = range.min.x; x <= range.max.x; ++x)
				for (auto y = range.min.y; y <= range.max.y; ++y)
					for (auto z = range.min.z; z <= range.max.z; ++z)
					{
						auto cell = cells.find({x, y, z});
						if (cell == cells.end())
							continue;
						unlinkFrom(cell->second);
						if (cell->second.empty())
							cells.erase(cell);
					}
		}
		element.level = Nowhere;
	}

	void SpatialGrid::SetBounds(Handle handle, const Bounds& padded, std::uint8_t trees)
	{
		auto& element = elements_[handle];
		element.trees |= trees;

		bool same = element.level != Nowhere && element.bounds.min == padded.min && element.bounds.max == padded.max;
		if (same)
			return;

		Unlink(handle);
		element.bounds = padded;
		Link(handle);
	}

	bool SpatialGrid::Matches(const Element& element, ListMask lists, std::uint8_t tree) const
	{
		return element.alive && !element.hidden && (element.trees & tree) && (element.lists & lists);
	}

	template <class Test>
	void SpatialGrid::Collect(ListMask lists, const Bounds& reach, const Test& test, const Sweep* sweep,
		std::vector<Match>& out) const
	{
		if (lists == 0)
			return;

		std::shared_lock lock(mutex_);
		auto tree = TreeOfQuery(lists);
		auto& visited = ThreadVisited();

		auto consider = [&](Handle handle) {
			const auto& element = elements_[handle];
			if (!Matches(element, lists, tree) || !visited.Visit(handle))
				return;
			if (test(element.bounds))
				out.push_back({handle, element.generation, element.entity});
		};

		auto considerRange = [&](const CellMap& cells, const CellRange& range) {
			for (auto x = range.min.x; x <= range.max.x; ++x)
				for (auto y = range.min.y; y <= range.max.y; ++y)
					for (auto z = range.min.z; z <= range.max.z; ++z)
					{
						auto cell = cells.find({x, y, z});
						if (cell == cells.end())
							continue;
						for (auto handle : cell->second)
							consider(handle);
					}
		};

		bool finite = Finite(reach);
		for (int level = 0; level < Levels; ++level)
		{
			const auto& cells = cells_[level];
			if (cells.empty())
				continue;

			double size = CellSizes[level];
			std::uint64_t occupied = cells.size();
			std::uint64_t whole = finite ? RangeAt(level, reach).Count() : UINT64_MAX;
			// inside out on some axis: no cells, as the stock voxel tree's loops find none
			if (whole == 0)
				continue;

			// a long sweep walks its path in slices no longer than a cell
			std::uint64_t slices = 0;
			std::uint64_t walk = UINT64_MAX;
			if (sweep && finite)
			{
				double longest = std::max({std::abs(sweep->delta.x), std::abs(sweep->delta.y), std::abs(sweep->delta.z)});
				double count = std::ceil(longest / size) + 1.0;
				if (count < 0x1p32)
				{
					slices = static_cast<std::uint64_t>(count);
					auto first = ReachBetween(sweep->start, PointAlong(*sweep, 1, slices), sweep->extents);
					// each slice costs a step even when it covers no cells
					auto perSlice = std::max<std::uint64_t>(RangeAt(level, first).Count(), 1);
					walk = perSlice > UINT64_MAX / slices ? UINT64_MAX : slices * perSlice;
				}
			}

			if (whole <= occupied && whole <= walk)
			{
				considerRange(cells, RangeAt(level, reach));
			}
			else if (walk <= occupied)
			{
				for (std::uint64_t slice = 0; slice < slices; ++slice)
				{
					auto piece = ReachBetween(PointAlong(*sweep, slice, slices), PointAlong(*sweep, slice + 1, slices), sweep->extents);
					considerRange(cells, RangeAt(level, piece));
				}
			}
			else
			{
				for (const auto& [cell, handles] : cells)
				{
					Bounds box{
						{static_cast<double>(cell.x) * size, static_cast<double>(cell.y) * size, static_cast<double>(cell.z) * size},
						{static_cast<double>(cell.x + 1) * size, static_cast<double>(cell.y + 1) * size, static_cast<double>(cell.z + 1) * size},
					};
					if (!Overlaps(box, reach) || !test(box))
						continue;
					for (auto handle : handles)
						consider(handle);
				}
			}
		}

		for (auto handle : oversized_)
			consider(handle);

		visited.Reset();
	}
}
