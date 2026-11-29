#pragma once

#include "gmx/lua/lua_api.h"
#include "gmx/math/vector.h"

#include <expected>
#include <string>

// What Lua places in the world that the engine keeps relative to the frame and that isn't an entity: a
// ProjectedTexture, a DynamicLight. One placed once and left would stay behind when the frame moves, so GMX remembers
// each one's world position. A DynamicLight moves with the frame. A ProjectedTexture is placed again after a frame
// has rendered, once the frame has moved or the player has moved far enough. A DynamicLight's pos also goes in from
// the frame, as Lua's positions do

namespace gmx::client
{
	std::expected<void, std::string> InstallWorldObjects(const lua::Api& api, lua::lua_State* L);

	/// As the frame moves to frame
	void ShiftLights(const math::Vector3d& frame);

	/// Once a frame has rendered. player is in world space
	void PlaceProjectedTextures(lua::lua_State* L, const math::Vector3d& frame, const math::Vector3d& player);
}
