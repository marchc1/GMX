#pragma once

#include "gmx/patching/patch.h"

#include <string_view>

// Telling people about new GMX releases, and gmx_update. A release build asks GitHub for the latest release a few
// seconds after starting: the game's main menu offers to update (Update runs gmx_update), a dedicated server says so
// in its console. A dev build never asks. Turned away by a server with a newer network version, the game offers to
// update too.
// gmx_update starts the updater (gmx/update/self_update.h) and closes the game, or the server from its console.
// The Lua goes in after menu/mainmenu.lua and, on a dedicated server, includes/init.lua as lua_shared loads them

namespace gmx::lua
{
	class UpdatePatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "lua updates"; }
		std::string_view Module() const override { return "lua_shared.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
