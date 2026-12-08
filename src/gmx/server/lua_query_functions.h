#pragma once

#include "gmx/lua/lua_api.h"

#include <expected>
#include <string>

// util.Trace* and ents.FindIn* with their positions in double. Far out the doubles are handed to the engine's
// partition and traces for the call, and what comes back is put in double

namespace gmx::server
{
	std::expected<void, std::string> InstallQueryFunctions(const lua::Api& api, lua::lua_State* L);
	/// util.IsInWorld false inside a GMX map's solid. Wraps what's already there, so it's installed last
	std::expected<void, std::string> InstallWorldChecks(const lua::Api& api, lua::lua_State* L);
}
