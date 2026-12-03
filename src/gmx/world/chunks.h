#pragma once

#include "gmx/world/generator.h"

#include <functional>
#include <string_view>
#include <vector>

namespace gmxbsp
{
	struct Map;
}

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

	/// The height of the first layer's ground at a point, as its mesh is at a detail. Nullopt where no layer makes ground
	std::optional<double> SurfaceAt(const World& world, double x, double y, int detail);

	/// Sets each mesh vertex's morph in a chunk generated at detail: to the next coarser detail's ground
	void SetMorphs(const World& world, GeneratedChunk& chunk);

	/// Empty only if no layer could have anything there, Full if any layer is solid all through
	Occupancy OccupancyOf(const World& world, const partition::Bounds& region);

	/// A model's triangles in its own space, nullptr for one there's none of
	using PropShapes = std::function<const TriangleMesh*(std::string_view model)>;

	/// What the chunks within rings of key make, as triangles in coordinates from origin: their meshes and their brushes'
	/// drawn faces, for lighting key among them. With props and propShapes, their props and key's own go in props as
	/// those shapes. The BSP-inserts they place aren't in it
	TriangleMesh SurroundingsOf(const World& world, const ChunkKey& key, const math::Vector3d& origin, int rings = 1,
		const PropShapes& propShapes = {}, TriangleMesh* props = nullptr);

	/// A map's static props as their shapes, in its coordinates: those vrad lets cast shadows
	TriangleMesh StaticPropShadows(const gmxbsp::Map& map, const PropShapes& propShapes);
}
