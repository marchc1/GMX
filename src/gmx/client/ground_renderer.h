#pragma once

#include "gmx/lua/lua_api.h"

#include <expected>
#include <string>

// Draws the world's ground around the camera, outside the island's own ground, with the island's material and a
// lightmap of the light vrad would bake into open ground. It draws through the client's own render and mesh
// libraries, from the hooks the game calls before a frame and before opaque renderables

namespace gmx::client
{
	std::expected<void, std::string> InstallGroundRenderer(const lua::Api& api, lua::lua_State* L);

	/// hook.Call("PreRender") from C++
	void PrepareGround(const lua::Api& api, lua::lua_State* L);

	/// hook.Call("PreDrawOpaqueRenderables", gamemode, depth, skybox, skybox3d) from C++
	void DrawGround(const lua::Api& api, lua::lua_State* L, bool depth, bool skybox3d);
}
