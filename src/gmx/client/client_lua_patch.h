#pragma once

#include "gmx/patching/patch.h"

// Client Lua speaks world space, as server Lua does, while the client's C++ works in its frame
// (client/client_frame_patch.h). On a GMX server the client's Lua state gets GMX's double Vector, and the position
// functions and hooks it has are wrapped: positions going in have the frame taken off, positions coming out have it
// put on. A networked entity's position is the double the server sent, while the client still has it there. A far
// entity's bones are the doubles kept when they were set up (client/bone_setup_patch.h), and its transform functions
// are worked out in double (client/far_entities.h). What's drawn with (render.Draw*, mesh.Position, cam.Start3D2D,
// cam.PushModelMatrix) is only converted while it's in world space (client/render_space.h).
// Hooks are converted where C++ calls them (CalcView, CalcVehicleView, CalcViewModelView, RenderScene,
// PlayerFootstep, DrawPhysgunBeam), not when Lua runs them itself.
// Off GMX servers nothing is installed

namespace gmx::lua
{
	struct lua_State;
}

namespace gmx::client
{
	/// The client's Lua state while it's on a GMX server, else null
	lua::lua_State* ClientLuaState();

	class ClientLuaPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "client lua world space"; }
		std::string_view Module() const override { return "client.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
