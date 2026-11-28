#pragma once

#include "gmx/lua/lua_api.h"

#include <expected>
#include <string>

// GMod's Lua VMatrix, in double. Behaves like the stock one (client.dll and server.dll in 2026.09.17), quirks
// included: GetRight and SetRight use minus column 1, NaN passes IsIdentity, IsZero and IsRotationMatrix, __eq is
// bitwise, column normalizing adds FLT_EPSILON, SetAngles scales rows by the old column lengths, and InvertTR2 inverts
// in place over itself. Translate, Rotate, Scale and Mul multiply on the right.
// Angles stay float: what's built from one is the double math of the float angle

namespace gmx::lua
{
	/// Replaces the C functions of registry.VMatrix and the global Matrix. Needs SetLoadedApi first
	std::expected<void, std::string> InstallMatrixLibrary(const Api& api, lua_State* L);
}
