#pragma once

#include "gmx/lua/lua_api.h"

#include <expected>
#include <string>

// Vectors the game stores as floats for Lua to read back: networked vars, DTVars, damage and effect positions.
// A far one is kept in double beside the store, and handed back while what the store holds is still it rounded

namespace gmx::server
{
	std::expected<void, std::string> InstallStoredVectors(const lua::Api& api, lua::lua_State* L);
}
