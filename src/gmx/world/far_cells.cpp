#include "gmx/world/far_cells.h"

#include "gmx/world/chunk_table.h"
#include "gmx/world/world.h"

#include <algorithm>
#include <cmath>
#include <set>

namespace gmx::world
{
	namespace
	{
		constexpr int Deepest = 24;

		FarKey Parent(const FarKey& key, int detail)
		{
			int shift = detail - key.detail;
			return {detail, {key.key.x >> shift, key.key.y >> shift, key.key.z >> shift}};
		}
	}

	int FarCoarsest(double chunkSize, double reach)
	{
		int detail = FarFinest + 2;
		while (detail < Deepest && std::ldexp(chunkSize, detail) * 2.0 < reach)
			++detail;
		return detail;
	}

	std::vector<FarKey> WantedFarCells(const World& world, const math::Vector3d& viewer, double reach)
	{
		int coarsest = FarCoarsest(world.chunkSize, reach);
		double size = std::ldexp(world.chunkSize, coarsest);
		// they're only looked at again when the viewer moves to another cell of the finest detail: a cell's worth more
		double out = reach + size;
		std::vector<std::pair<FarKey, double>> wanted;
		auto split = [&](this auto& self, int detail, const ChunkKey& key) -> void {
			auto bounds = ChunkBounds(key, std::ldexp(world.chunkSize, detail));
			auto occupancy = OccupancyOf(world, bounds);
			if (occupancy == Occupancy::Empty)
				return;
			double distance = DistanceTo(bounds, viewer);
			// nothing in a solid cell is seen
			if (occupancy == Occupancy::Maybe && detail > FarFinest && distance < std::ldexp(world.chunkSize, detail) * FarSplit)
			{
				for (std::int64_t i = 0; i < 8; ++i)
					self(detail - 1, {key.x * 2 + (i & 1), key.y * 2 + ((i >> 1) & 1), key.z * 2 + ((i >> 2) & 1)});
				return;
			}
			wanted.push_back({{detail, key}, distance});
		};
		auto centre = ChunkAt(viewer, size);
		auto cells = static_cast<std::int64_t>(std::ceil(out / size));
		for (auto x = centre.x - cells; x <= centre.x + cells; ++x)
			for (auto y = centre.y - cells; y <= centre.y + cells; ++y)
				for (auto z = centre.z - cells; z <= centre.z + cells; ++z)
				{
					ChunkKey key{x, y, z};
					if (DistanceTo(ChunkBounds(key, size), viewer) <= out)
						split(coarsest, key);
				}
		std::ranges::sort(wanted, [](const auto& a, const auto& b) {
			if (a.first.detail != b.first.detail)
				return a.first.detail > b.first.detail;
			if (a.second != b.second)
				return a.second < b.second;
			return a.first < b.first;
		});
		std::vector<FarKey> keys;
		keys.reserve(wanted.size());
		for (const auto& [key, distance] : wanted)
			keys.push_back(key);
		return keys;
	}

	bool Overlap(const FarKey& a, const FarKey& b)
	{
		if (a.detail >= b.detail)
			return Parent(b, a.detail) == a;
		return Parent(a, b.detail) == b;
	}

	std::vector<FarKey> FarCellsToDraw(std::span<const FarKey> wanted, std::span<const FarKey> made)
	{
		std::set<FarKey> have(made.begin(), made.end());
		std::set<FarKey> standIns;
		for (const auto& key : wanted)
		{
			if (have.contains(key))
				continue;
			for (const auto& other : made)
			{
				if (Overlap(other, key))
					standIns.insert(other);
			}
		}
		std::vector<FarKey> drawn;
		auto covered = [&](const FarKey& key) {
			return std::ranges::any_of(standIns, [&](const FarKey& standIn) { return standIn != key && standIn.detail >= key.detail && Overlap(standIn, key); });
		};
		for (const auto& standIn : standIns)
		{
			if (!covered(standIn))
				drawn.push_back(standIn);
		}
		for (const auto& key : wanted)
		{
			if (have.contains(key) && !covered(key))
				drawn.push_back(key);
		}
		return drawn;
	}

	FarCellMaker::FarCellMaker(std::shared_ptr<const World> world, int threads, std::function<void()> onWorker)
		: world_(std::move(world)), onWorker_(std::move(onWorker))
	{
		for (int i = 0; i < std::max(threads, 1); ++i)
			threads_.emplace_back([this] { Work(); });
	}

	FarCellMaker::~FarCellMaker()
	{
		{
			std::lock_guard lock(mutex_);
			stop_ = true;
		}
		wake_.notify_all();
		threads_.clear();
	}

	void FarCellMaker::Want(std::vector<FarKey> keys)
	{
		{
			std::lock_guard lock(mutex_);
			waiting_ = std::move(keys);
			next_ = 0;
		}
		wake_.notify_all();
	}

	std::vector<std::pair<FarKey, GeneratedChunk>> FarCellMaker::Take()
	{
		std::lock_guard lock(mutex_);
		return std::exchange(made_, {});
	}

	void FarCellMaker::Work()
	{
		if (onWorker_)
			onWorker_();
		for (;;)
		{
			FarKey key;
			{
				std::unique_lock lock(mutex_);
				wake_.wait(lock, [&] { return stop_ || next_ < waiting_.size(); });
				if (stop_)
					return;
				key = waiting_[next_++];
			}
			auto chunk = GenerateChunk(*world_, key.key, key.detail);
			std::lock_guard lock(mutex_);
			made_.emplace_back(key, std::move(chunk));
		}
	}
}
