#pragma once

#include "gmx/lua/lua_api.h"
#include "gmx/math/vector.h"

#include <expected>
#include <optional>
#include <string>

// Lua's VMatrix is 16 floats: its translation is 1024-unit steps at 2^33. GMX keeps a far translation in double
// beside it, valid while the floats are still it rounded, and the VMatrix functions that read, write or combine
// translations use it. Rotation and scale stay the floats they are

namespace gmx::server
{
	/// The VMatrix at a stack index: its 16 floats, row-major
	float* MatrixAt(lua::lua_State* L, int index);

	/// Its translation, in double where GMX has it
	math::Vector3d MatrixTranslation(const float* matrix);
	/// Writes the floats, and keeps the double if they can't hold it
	void SetMatrixTranslation(float* matrix, const math::Vector3d& translation);

	std::expected<void, std::string> InstallMatrixFunctions(const lua::Api& api, lua::lua_State* L);
}
