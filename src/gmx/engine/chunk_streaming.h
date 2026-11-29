#pragma once

#include "gmx/math/vector.h"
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
	/// Where islands' maps are, when a world is opened: the MOD search path's maps folders
	void SetMapFolders(std::vector<std::filesystem::path> folders);

	/// A viewer's position, by anything that tells viewers apart. One that stops reporting is dropped after a second.
	/// Any thread
	void SetViewer(const void* viewer, const math::Vector3d& position);

	/// Main thread. Loads and drops chunks around the viewers
	void UpdateChunks();

	/// The chunks loaded for the current world, or null without one. Any thread
	std::shared_ptr<const world::ChunkSnapshot> LoadedChunks();

	/// Where an island's map is, in the maps folders. Any thread
	std::expected<std::filesystem::path, std::string> IslandMapPath(std::string_view map);
}
