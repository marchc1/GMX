#pragma once

#include "gmx/lua/lua_api.h"

#include <cstdint>
#include <expected>
#include <span>
#include <string>

// Lua functions whose stock code works world positions out in float from entities' floats and its own arguments.
// Far out each runs in an entity frame (server/entity_frame.h): world points it's given are made relative to the
// frame, the entities involved are placed in it, and the world points it gives back are put back in double

namespace gmx::server
{
	struct FramedFunction
	{
		/// A metatable, or with library set, a library's function
		const char* meta = nullptr;
		const char* library = nullptr;
		const char* name = nullptr;
		/// Bit n: argument n is a world point
		std::uint32_t points = 0;
		/// Bit n: argument n is an entity to place in the frame too
		std::uint32_t entities = 0;
		/// Bit n: result n is a world point
		std::uint32_t results = 0;
		/// Bit n: argument n is a table whose Src, Pos, StartPos and HitPos are world points (a bullet)
		std::uint32_t tables = 0;
		/// Table results' Pos, HitPos and StartPos are world points
		bool fields = false;
		/// The frame is at the entity in argument 1; otherwise at the first world point
		bool atSelf = true;
		/// Argument 1 is a nextbot's locomotion (CLuaLocomotion), standing for its nextbot
		bool locomotion = false;
		/// Damage infos it makes report its first world point, where its own frame is
		bool reportsOrigin = false;
		/// Only for entities of these classes or derived ones, if set (null-terminated)
		const char* const* classes = nullptr;
	};

	std::span<const FramedFunction> FramedFunctions();

	/// Wraps every one that exists. Ones that don't are listed in the error, and the rest are still wrapped
	std::expected<void, std::string> InstallFramedFunctions(const lua::Api& api, lua::lua_State* L);
}
