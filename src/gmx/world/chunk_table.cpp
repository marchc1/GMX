#include "gmx/world/chunk_table.h"

#include "gmx/world/world.h"

#include <algorithm>
#include <cmath>
#include <format>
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
		std::vector<Brush> brushes;
		for (auto& layer : generated.layers)
		{
			std::ranges::move(layer.brushes, std::back_inserter(brushes));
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
		if (brushes.empty())
			return chunk;
		chunk->generated = true;
		auto bounds = ChunkBounds(key, world_->chunkSize);
		auto id = std::format("chunk {},{},{}", key.x, key.y, key.z);
		auto map = source_.GeneratedMap(brushes, bounds.min, world_->skyLdr ? &*world_->skyLdr : nullptr);
		if (!map)
		{
			failed_.emplace(id, map.error());
			return chunk;
		}
		auto piece = source_.BspInsertCollision({id, *map, bounds.min, 0, bounds});
		if (!piece)
		{
			failed_.emplace(id, piece.error());
			return chunk;
		}
		chunk->collision.push_back(std::move(*piece));
		return chunk;
	}

	void ChunkTable::Update(std::span<const math::Vector3d> viewers, double range, double margin, std::span<const math::Vector3d> colliders,
		double colliderRange)
	{
		double size = world_->chunkSize;
		bool changed = false;
		std::vector<std::pair<math::Vector3d, double>> reaches;
		for (const auto& viewer : viewers)
			reaches.emplace_back(viewer, range);
		for (const auto& collider : colliders)
			reaches.emplace_back(collider, colliderRange);

		// drop what's past every viewer's and collider's reach
		for (auto it = loaded_.begin(); it != loaded_.end();)
		{
			auto bounds = ChunkBounds(it->first, size);
			bool kept = std::ranges::any_of(reaches, [&](const auto& reach) { return DistanceTo(bounds, reach.first) <= reach.second + margin; });
			if (kept)
				++it;
			else
			{
				it = loaded_.erase(it);
				changed = true;
			}
		}

		std::set<ChunkKey> empty;
		for (const auto& [viewer, distance] : reaches)
		{
			auto centre = ChunkAt(viewer, size);
			auto reach = static_cast<std::int64_t>(std::ceil(distance / size));
			for (auto x = centre.x - reach; x <= centre.x + reach; ++x)
				for (auto y = centre.y - reach; y <= centre.y + reach; ++y)
					for (auto z = centre.z - reach; z <= centre.z + reach; ++z)
					{
						ChunkKey key{x, y, z};
						if (loaded_.contains(key) || empty.contains(key))
							continue;
						auto bounds = ChunkBounds(key, size);
						if (DistanceTo(bounds, viewer) > distance)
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
