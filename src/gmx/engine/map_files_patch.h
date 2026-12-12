#pragma once

#include "gmx/level/level.h"
#include "gmx/patching/patch.h"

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

	/// The game's IFileSystem and its IBaseFileSystem: through CreateInterface where it's registered, else the one the
	/// patch's hooks have seen (64-bit Linux's dedicated server keeps it to itself). Null before either
	void* GameFileSystem();
	void* GameBaseFileSystem();

	/// CacheFolder of the game's file system, once it's loaded
	std::optional<std::filesystem::path> GameCacheFolder();

	/// The GMX map (gmxmap.h) the engine opened last, or null when that was another map. The engine reads it as the stock
	/// map it is, and GMX reads its world the first time this asks for it. Every other level GMX has read is let go
	std::shared_ptr<const level::Level> LastOpenedLevel();

	/// Lets go of a level once its map is over: it's read again the next time its map is opened
	void ForgetLevel(const level::Level* level);

	class MapFilesPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "GMX map files"; }
		std::string_view Module() const override { return platform::FileSystemModule; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
