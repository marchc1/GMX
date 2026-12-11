#pragma once

#include "gmx/patching/patch.h"

#include <string>

// The main menu shows GMX's state under the game's version, top right: installed, or how many patches failed.
// No line at all means GMX didn't load, as after Steam's file check puts the stock launcher.dll back.
// The menu's own Lua can't be changed on disk, so a few lines are added to menu/mainmenu.lua as lua_shared loads it
// (lua/chunk_loader.h). Once it loads, GameUI's dialogs get what the server is (client/vgui_status.h)

namespace gmx::lua
{
	/// "GMX: installed (2026121101)", or how many patches failed
	std::string MenuStatusText(int failed);

	class MenuStatusPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "lua main menu status"; }
		std::string_view Module() const override { return "lua_shared.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
