#pragma once

#include "gmx/lua/lua_api.h"

#include <vector>

// What game code hands Lua from inside an entity frame was worked out relative to it: trace tables, bullet tables,
// damage positions. On the way into Lua those are put in world space. Bullets and damage, which the game reads again,
// go back in the frame on the way out; traces stay, since Lua may keep them. Plain Vectors are left alone: a position
// and a direction look the same

namespace gmx::server
{
	class EntityFrame;

	struct ConvertedArguments
	{
		/// Registry slots of bullet tables to put back
		std::vector<int> tables;
		/// CTakeDamageInfo objects
		std::vector<void*> damage;
	};

	/// Arguments are the top `arguments` values on L's stack
	ConvertedArguments ArgumentsToWorld(lua::lua_State* L, int arguments, const EntityFrame& frame);
	void ArgumentsToFrame(lua::lua_State* L, const ConvertedArguments& converted, const EntityFrame& frame);
}
