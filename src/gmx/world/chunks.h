#pragma once

#include "gmx/world/generator.h"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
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

	/// Sets each mesh vertex's sun: how much of it gets past the ground toward it, the light going travel, softened over a
	/// few degrees. Ground further than the far range doesn't count
	void SetSunReach(const World& world, GeneratedChunk& chunk, const math::Vector3d& travel);

	/// Empty only if no layer could have anything there, Full if any layer is solid all through
	Occupancy OccupancyOf(const World& world, const partition::Bounds& region);

	/// Full-detail chunks kept once generated, the latest asked for, for work that asks for the same ones again, as
	/// neighbours lit among each other do. Any thread
	class ChunkCache
	{
	public:
		ChunkCache(std::shared_ptr<const World> world, std::size_t keep);

		std::shared_ptr<const GeneratedChunk> Of(const ChunkKey& key);

	private:
		std::shared_ptr<const World> world_;
		std::size_t keep_;
		std::mutex mutex_;
		std::map<ChunkKey, std::pair<std::shared_ptr<const GeneratedChunk>, std::uint64_t>> chunks_;
		std::uint64_t asked_ = 0;
	};

	/// A model's triangles in its own space, nullptr for one there's none of
	using PropShapes = std::function<const TriangleMesh*(std::string_view model)>;

	/// What the chunks within rings of key make, as triangles in coordinates from origin: their meshes and their brushes'
	/// drawn faces, for lighting key among them. With props and propShapes, their props and key's own go in props as
	/// those shapes. The BSP-inserts they place aren't in it. Chunks come from cache when given
	TriangleMesh SurroundingsOf(const World& world, const ChunkKey& key, const math::Vector3d& origin, int rings = 1,
		const PropShapes& propShapes = {}, TriangleMesh* props = nullptr, ChunkCache* cache = nullptr);

	/// What the chunks from low to high, both included, make, as SurroundingsOf has it, and all their props. ranges gets
	/// each chunk's triangles in it, from first up to second
	TriangleMesh BlockOf(const World& world, const ChunkKey& low, const ChunkKey& high, const math::Vector3d& origin,
		const PropShapes& propShapes = {}, TriangleMesh* props = nullptr, ChunkCache* cache = nullptr,
		std::map<ChunkKey, std::pair<std::size_t, std::size_t>>* ranges = nullptr);

	/// A map's static props as their shapes, in its coordinates: those vrad lets cast shadows
	TriangleMesh StaticPropShadows(const gmxbsp::Map& map, const PropShapes& propShapes);
}
