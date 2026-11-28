#pragma once

#include "gmx/lua/lua_api.h"

#include <expected>
#include <string>

// net.WriteVector sends Source's coord encoding: clamped to +-16384, in 1/32 steps. Between GMX peers (while origins
// are wide, engine/origin_encoding_patch.h) it sends three doubles instead, with net.WriteDouble, and
// net.ReadVector reads them back. net.WriteMatrix and net.ReadMatrix do the same with all 16 of a VMatrix. Both ends
// have to be GMX, so it's installed only on a wide server or client

namespace gmx::lua
{
	std::expected<void, std::string> InstallWideNetVectors(const Api& api, lua_State* L);
}
