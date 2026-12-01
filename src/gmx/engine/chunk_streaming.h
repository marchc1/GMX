#pragma once

#include "gmx/math/vector.h"
#include "gmx/partition/spatial_grid.h"
#include "gmx/world/chunk_table.h"

#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <memory>
#include <vector>

// The current world's loaded chunks. Viewers (every player on a server, bots too, and a client's own player) report
// where they are, then the main thread loads the chunks around them and drops the rest. Traces read the result on any
// thread

namespace gmx::engine
{
	/// Where BSP-inserts' maps are, when a world is opened: the MOD search path's maps folders
	void SetMapFolders(std::vector<std::filesystem::path> folders);

	/// A viewer's position, by anything that tells viewers apart. One that stops reporting is dropped after a second.
	/// Any thread
	void SetViewer(const void* viewer, const math::Vector3d& position);

	/// Something that needs the world's collision around it, as a physics object that can move: the chunks within a
	/// chunk of it load. Dropped like a viewer. Any thread
	void SetCollider(const void* collider, const math::Vector3d& position);

	/// Main thread. Loads and drops chunks around the viewers
	void UpdateChunks();

	/// The chunks loaded for the current world, or null without one. Any thread
	std::shared_ptr<const world::ChunkSnapshot> LoadedChunks();

	/// Where a BSP-insert's map is, in the maps folders. Any thread
	std::expected<std::filesystem::path, std::string> BspInsertMapPath(std::string_view map);

	/// Every map in the maps folders, sorted. Any thread
	std::vector<std::string> BspInsertMapNames();

	/// A map's bounds in its own coordinates. Any thread
	std::expected<partition::Bounds, std::string> BspInsertMapBounds(std::string_view map);

	/// Places a BSP-insert over the world's own while the map runs, until it changes. Loaded and dropped with the chunks
	/// around it, as the world's BSP-inserts are. An id already placed stays as it is. Main thread
	std::expected<void, std::string> PlaceBspInsert(const std::string& id, std::string_view map, const math::Vector3d& origin,
		int quarterTurns);

	/// False when no BSP-insert has that id. Main thread
	bool RemoveBspInsert(std::string_view id);
	void ClearBspInserts();

	/// The BSP-inserts placed while the map runs, ids in their id. Main thread
	std::vector<world::BspInsertPlacement> PlacedBspInserts();
}
