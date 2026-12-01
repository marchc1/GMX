#include "gmx/world/chunk_table.h"

#include "gmx/world/world.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <unordered_set>

namespace gmx::world
{
	double DistanceTo(const partition::Bounds& box, const math::Vector3d& point)
	{
		double squared = 0.0;
		for (std::size_t axis = 0; axis < 3; ++axis)
		{
			double outside = std::max({box.min[axis] - point[axis], 0.0, point[axis] - box.max[axis]});
			squared += outside * outside;
		}
		return std::sqrt(squared);
	}

	ChunkTable::ChunkTable(std::shared_ptr<const World> world, PieceSource& source)
		: world_(std::move(world)), source_(source), snapshot_(std::make_shared<const ChunkSnapshot>())
	{
	}

	std::shared_ptr<const LoadedChunk> ChunkTable::Load(const ChunkKey& key)
	{
		auto generated = GenerateChunk(*world_, key);
		auto chunk = std::make_shared<LoadedChunk>();
		chunk->key = key;
		chunk->level = LoadLevel::Full;
		for (auto& layer : generated.layers)
		{
			std::ranges::move(layer.brushes, std::back_inserter(chunk->brushes));
			for (const auto& bspInsert : layer.bspInserts)
			{
				if (failed_.contains(bspInsert.id))
					continue;
				if (auto known = bspInserts_.find(bspInsert.id); known != bspInserts_.end())
				{
					if (auto piece = known->second.lock())
					{
						chunk->collision.push_back(std::move(piece));
						continue;
					}
				}
				auto piece = source_.BspInsertCollision(bspInsert);
				if (!piece)
				{
					failed_.emplace(bspInsert.id, piece.error());
					continue;
				}
				bspInserts_[bspInsert.id] = *piece;
				chunk->collision.push_back(std::move(*piece));
			}
		}
		return chunk;
	}

	void ChunkTable::Update(std::span<const math::Vector3d> viewers, double range, double margin)
	{
		double size = world_->chunkSize;
		bool changed = false;

		// drop what's past every viewer's reach
		for (auto it = loaded_.begin(); it != loaded_.end();)
		{
			auto bounds = ChunkBounds(it->first, size);
			bool kept = std::ranges::any_of(viewers, [&](const auto& viewer) { return DistanceTo(bounds, viewer) <= range + margin; });
			if (kept)
				++it;
			else
			{
				it = loaded_.erase(it);
				changed = true;
			}
		}

		std::set<ChunkKey> empty;
		for (const auto& viewer : viewers)
		{
			auto centre = ChunkAt(viewer, size);
			auto reach = static_cast<std::int64_t>(std::ceil(range / size));
			for (auto x = centre.x - reach; x <= centre.x + reach; ++x)
				for (auto y = centre.y - reach; y <= centre.y + reach; ++y)
					for (auto z = centre.z - reach; z <= centre.z + reach; ++z)
					{
						ChunkKey key{x, y, z};
						if (loaded_.contains(key) || empty.contains(key))
							continue;
						auto bounds = ChunkBounds(key, size);
						if (DistanceTo(bounds, viewer) > range)
							continue;
						if (OccupancyOf(*world_, bounds) == Occupancy::Empty)
						{
							empty.insert(key);
							continue;
						}
						loaded_.emplace(key, Load(key));
						changed = true;
					}
		}
		if (!changed)
			return;

		auto snapshot = std::make_shared<ChunkSnapshot>();
		std::unordered_set<const CollisionPiece*> seen;
		for (const auto& [key, chunk] : loaded_)
		{
			snapshot->chunks.emplace(key, chunk);
			for (const auto& piece : chunk->collision)
			{
				if (seen.insert(piece.get()).second)
					snapshot->pieces.push_back(piece);
			}
		}
		snapshot_.store(std::move(snapshot));
	}
}
