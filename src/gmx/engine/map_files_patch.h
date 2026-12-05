#pragma once

#include "gmx/level/level.h"
#include "gmx/patching/patch.h"
#include "gmx/world/world.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

// The engine reads maps in stock layouts. When it opens a GMX map, it gets a stock copy instead: the map narrowed
// to stock by gmxbsplib, written once to the mod's cache/gmx folder. Opens, search paths (a map's pakfile) and the
// version checks all see that copy. GMX's own reads see the map as it is

namespace gmx::engine
{
	/// While one lives, opens on this thread see map files as they are
	class RawMapFiles
	{
	public:
		RawMapFiles();
		~RawMapFiles();
		RawMapFiles(const RawMapFiles&) = delete;
		RawMapFiles& operator=(const RawMapFiles&) = delete;
	};

	/// The mod's cache/gmx folder, where GMX keeps what it makes from maps
	std::filesystem::path CacheFolder(void* fileSystem);

	/// CacheFolder of the game's file system, once it's loaded
	std::optional<std::filesystem::path> GameCacheFolder();

	/// Searches the BSP-insert map's pakfile, unpacked into the cache, after everything else in GAME. Once per map.
	/// NOTE: the file system keeps one .bsp's pakfile mounted at a time. filesystem_stdio.dll 0x180015eb0 in 2026.09.17 drops
	/// the others before mounting a new one
	void MountBspInsertPakfile(const std::string& map, const std::filesystem::path& file);

	/// The world of the GMX map the engine opened last, or null when that was a stock map
	std::shared_ptr<const world::World> LastOpenedWorld();

	/// The GMX map (gmxmap.h) the engine opened last, or null when that was another map. The engine reads it as the stock
	/// map it is, and GMX reads its world when it's opened
	std::shared_ptr<const level::Level> LastOpenedLevel();

	class MapFilesPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "GMX map files"; }
		std::string_view Module() const override { return "filesystem_stdio.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
