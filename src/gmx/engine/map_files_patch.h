#pragma once

#include "gmx/patching/patch.h"
#include "gmx/world/world.h"

#include <memory>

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

	/// The world of the GMX map the engine opened last, or null when that was a stock map
	std::shared_ptr<const world::World> LastOpenedWorld();

	class MapFilesPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "GMX map files"; }
		std::string_view Module() const override { return "filesystem_stdio.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
