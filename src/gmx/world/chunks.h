#pragma once

#include "gmx/world/generator.h"

#include <vector>

namespace gmx::world
{
	struct World;

	ChunkKey ChunkAt(const math::Vector3d& point, double chunkSize);
	partition::Bounds ChunkBounds(const ChunkKey& key, double chunkSize);

	/// Every layer's content in one chunk, in layer order
	struct GeneratedChunk
	{
		ChunkRequest request;
		std::vector<ChunkContent> layers;
		std::vector<Stamp> stamps;
	};

	/// key counts chunks of the world's chunk size times 2^detail
	GeneratedChunk GenerateChunk(const World& world, const ChunkKey& key, int detail = 0);

	/// Empty only if no layer could have anything there, Full if any layer is solid all through
	Occupancy OccupancyOf(const World& world, const partition::Bounds& region);

	/// What the chunks within rings of key make, as triangles in coordinates from origin: their meshes and their brushes'
	/// drawn faces, for lighting key among them. The BSP-inserts they place aren't in it
	TriangleMesh SurroundingsOf(const World& world, const ChunkKey& key, const math::Vector3d& origin, int rings = 1);
}
