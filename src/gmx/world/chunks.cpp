#include "gmx/world/chunks.h"

#include "gmx/world/world.h"

#include <cmath>
#include <ranges>

namespace gmx::world
{
	ChunkKey ChunkAt(const math::Vector3d& point, double chunkSize)
	{
		auto cell = [&](double value) { return static_cast<std::int64_t>(std::floor(value / chunkSize)); };
		return {cell(point.x), cell(point.y), cell(point.z)};
	}

	partition::Bounds ChunkBounds(const ChunkKey& key, double chunkSize)
	{
		math::Vector3d min{static_cast<double>(key.x) * chunkSize, static_cast<double>(key.y) * chunkSize,
			static_cast<double>(key.z) * chunkSize};
		return {min, min + math::Vector3d{chunkSize, chunkSize, chunkSize}};
	}

	GeneratedChunk GenerateChunk(const World& world, const ChunkKey& key, int detail)
	{
		GeneratedChunk chunk;
		chunk.request.key = key;
		chunk.request.detail = detail;
		chunk.request.seed = world.seed;
		chunk.request.bounds = ChunkBounds(key, std::ldexp(world.chunkSize, detail));

		for (std::size_t i = 0; i < world.layers.size(); ++i)
		{
			auto first = chunk.stamps.size();
			world.layers[i].generator->StampsIn(chunk.request, chunk.stamps);
			for (auto& stamp : chunk.stamps | std::views::drop(first))
				stamp.layer = i;
		}

		chunk.layers.resize(world.layers.size());
		std::vector<Stamp> others;
		for (std::size_t i = 0; i < world.layers.size(); ++i)
		{
			const auto& layer = world.layers[i];
			if (layer.generator->OccupancyIn(chunk.request.bounds) == Occupancy::Empty)
				continue;
			others.clear();
			for (const auto& stamp : chunk.stamps)
			{
				if (stamp.layer != i)
					others.push_back(stamp);
			}
			LayerReads reads;
			for (auto read : layer.reads)
				reads.Add(world.layers[read].name, &chunk.layers[read]);
			auto& content = chunk.layers[i];
			layer.generator->Generate(chunk.request, others, reads, content);
			// unique across the world, not just the layer
			for (auto& bspInsert : content.bspInserts)
				bspInsert.id = bspInsert.id.empty() ? layer.name : layer.name + "/" + bspInsert.id;
		}
		return chunk;
	}

	Occupancy OccupancyOf(const World& world, const partition::Bounds& region)
	{
		auto occupancy = Occupancy::Empty;
		for (const auto& layer : world.layers)
		{
			auto each = layer.generator->OccupancyIn(region);
			if (each == Occupancy::Full)
				return Occupancy::Full;
			if (each == Occupancy::Maybe)
				occupancy = Occupancy::Maybe;
		}
		return occupancy;
	}
}
