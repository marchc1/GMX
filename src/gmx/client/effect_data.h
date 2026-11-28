#pragma once

#include "gmx/client/client_binary.h"
#include "gmx/lua/lua_api.h"

#include <expected>
#include <string>

// A CEffectData is a container Lua fills, then plays with util.Effect, maybe frames later. Its origin and start stay
// world positions while Lua has them: data from EffectData() and what Lua sets are kept in double beside the data, as
// the server does (server/lua_stored_vectors.h), and util.Effect makes them relative to the frame just for the effect.
// Data the engine filled itself (EFFECT:Init's, from an effect the server sent) is relative to the frame, and reading
// it puts the frame back on

namespace gmx::client
{
	std::expected<void, std::string> InstallEffectData(const lua::Api& api, lua::lua_State* L, const ClientBinary& binary);
}
