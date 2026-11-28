#pragma once

#include "gmx/lua/lua_api.h"

#include <expected>
#include <string>

// The server's VMatrix: GMX's double one (lua/matrix_library.h), and PhysObj:GetPositionMatrix with the object's
// double position

namespace gmx::server
{
	std::expected<void, std::string> InstallMatrixFunctions(const lua::Api& api, lua::lua_State* L);
}
