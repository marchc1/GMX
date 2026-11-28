#pragma once

#include "gmx/lua/lua_api.h"
#include "gmx/math/vector.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

// An entity far from the client's frame has coarse floats, and stock's float math on them is as coarse. Lua's
// functions that work from an entity's transform (LocalToWorld, WorldToLocal, GetWorldTransformMatrix,
// WorldSpaceCenter, WorldSpaceAABB, NearestPoint) give the same math in double instead, from its exact origin, the way
// the server's do (server/lua_entity_functions.cpp). The double answer is only taken when stock's float one agrees
// with it, within the float steps of what it was worked out from.
// EyePos stays stock's: what it adds to the origin depends on the kind of entity

namespace gmx::client
{
	/// An entity's origin in double from its floats (from the frame): the double the server sent, while the client
	/// still has the entity there, else the floats from the frame
	math::Vector3d ExactOrigin(std::uint32_t handle, const math::Vector3f& floats, const math::Vector3d& frame);

	/// Where an entity's floats are measured from: the frame, or its own origin while its bones are set up
	std::optional<math::Vector3d> FrameOfEntity(std::optional<std::uint32_t> handle);

	std::expected<void, std::string> InstallFarEntityFunctions(const lua::Api& api, lua::lua_State* L);
}
