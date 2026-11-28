#pragma once

#include "gmx/patching/patch.h"

#include <string>

// The main menu shows GMX's state under the game's version, top right: installed, or how many patches failed.
// No line at all means GMX didn't load, as after Steam's file check puts the stock launcher.dll back.
// The loading screen shows whether the server being joined runs GMX (engine/handshake_patch.h).
// The menu's own Lua can't be changed on disk, so a few lines are added to menu/mainmenu.lua and menu/loading.lua as
// lua_shared loads them (lua/chunk_loader.h)

namespace gmx::lua
{
	/// "GMX: installed (0.1.0)", or how many patches failed
	std::string MenuStatusText(int failed);

	class MenuStatusPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "lua main menu status"; }
		std::string_view Module() const override { return "lua_shared.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
