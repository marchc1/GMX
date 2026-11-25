#pragma once

#include "gmx/lua/lua_api.h"

#include <expected>
#include <string>

// Entity:GetPos/SetPos and PhysObj:GetPos/SetPos with the double positions. Each wraps the stock function, which
// still does all the work (validation, teleporting, waking), then puts the double in or applies it.
// Installed wherever the stock function is in the registry's metatables, so derived classes get it too

namespace gmx::server
{
	std::expected<void, std::string> InstallEntityFunctions(const lua::Api& api, lua::lua_State* L);
}
