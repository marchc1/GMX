#pragma once

#include "gmx/lua/lua_api.h"

// The global gmx table. Lua tells GMX is running by it, a GMX map's guard among them (gmxc's GuardCode)

namespace gmx::lua
{
	/// Makes it if there isn't one
	void InstallGmxTable(const Api& api, lua_State* L);
}
