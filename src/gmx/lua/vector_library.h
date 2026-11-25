#pragma once

#include "gmx/lua/lua_api.h"

#include <expected>
#include <string>

// GMod's Lua Vector, in double. Behaves like the stock one, quirks included (2 / v is v / 2, fields go by their first
// letter), checked against the stock server in game.
// Angle, AngleEx, Random and ToColor stay stock: they read the float copy, and what they write is adopted

namespace gmx::lua
{
	/// Replaces the C functions of registry.Vector and the global Vector. Needs SetLoadedApi first
	std::expected<void, std::string> InstallVectorLibrary(const Api& api, lua_State* L);
}
