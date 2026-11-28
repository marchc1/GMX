#pragma once

#include "gmx/platform/module.h"

#include <cstddef>
#include <expected>
#include <string>

// The LuaJIT 2.1 C API lua_shared exports, resolved at runtime

namespace gmx::lua
{
	struct lua_State;
	using CFunction = int (*)(lua_State*);

	inline constexpr int RegistryIndex = -10000;
	inline constexpr int GlobalsIndex = -10002;
	inline constexpr int MultipleReturns = -1;

	constexpr int UpvalueIndex(int i)
	{
		return GlobalsIndex - i;
	}

	enum Type : int
	{
		None = -1,
		Nil = 0,
		Boolean = 1,
		LightUserdata = 2,
		Number = 3,
		String = 4,
		Table = 5,
		Function = 6,
		Userdata = 7,
	};

	struct Api
	{
		int (*gettop)(lua_State*) = nullptr;
		void (*settop)(lua_State*, int) = nullptr;
		void (*pushvalue)(lua_State*, int) = nullptr;
		void (*insert)(lua_State*, int) = nullptr;
		void (*remove)(lua_State*, int) = nullptr;
		int (*type)(lua_State*, int) = nullptr;
		int (*isnumber)(lua_State*, int) = nullptr;
		double (*tonumber)(lua_State*, int) = nullptr;
		int (*toboolean)(lua_State*, int) = nullptr;
		const char* (*tolstring)(lua_State*, int, std::size_t*) = nullptr;
		void* (*touserdata)(lua_State*, int) = nullptr;
		int (*iscfunction)(lua_State*, int) = nullptr;
		CFunction (*tocfunction)(lua_State*, int) = nullptr;
		const void* (*topointer)(lua_State*, int) = nullptr;
		std::size_t (*objlen)(lua_State*, int) = nullptr;
		void (*pushnil)(lua_State*) = nullptr;
		void (*pushnumber)(lua_State*, double) = nullptr;
		void (*pushboolean)(lua_State*, int) = nullptr;
		void (*pushlightuserdata)(lua_State*, void*) = nullptr;
		void (*pushstring)(lua_State*, const char*) = nullptr;
		void (*pushlstring)(lua_State*, const char*, std::size_t) = nullptr;
		void (*pushcclosure)(lua_State*, CFunction, int) = nullptr;
		void* (*newuserdata)(lua_State*, std::size_t) = nullptr;
		void (*getfield)(lua_State*, int, const char*) = nullptr;
		void (*setfield)(lua_State*, int, const char*) = nullptr;
		void (*rawget)(lua_State*, int) = nullptr;
		void (*rawset)(lua_State*, int) = nullptr;
		void (*rawseti)(lua_State*, int, int) = nullptr;
		int (*rawequal)(lua_State*, int, int) = nullptr;
		void (*createtable)(lua_State*, int, int) = nullptr;
		int (*getmetatable)(lua_State*, int) = nullptr;
		int (*setmetatable)(lua_State*, int) = nullptr;
		int (*next)(lua_State*, int) = nullptr;
		void (*call)(lua_State*, int, int) = nullptr;
		int (*error)(lua_State*) = nullptr;
		int (*typerror)(lua_State*, int, const char*) = nullptr;
		int (*argerror)(lua_State*, int, const char*) = nullptr;
		double (*checknumber)(lua_State*, int) = nullptr;
		/// Pushes "chunk:line: " for the function at that level, as luaL_error puts before its message
		void (*where)(lua_State*, int) = nullptr;

		// only for running Lua outside the game
		lua_State* (*newstate)() = nullptr;
		void (*openlibs)(lua_State*) = nullptr;
		int (*loadstring)(lua_State*, const char*) = nullptr;
		int (*pcall)(lua_State*, int, int, int) = nullptr;
		void (*close)(lua_State*) = nullptr;

		static std::expected<Api, std::string> Load(const ModuleImage& luaShared);
	};

	/// Once lua_shared.dll has loaded
	const Api* LoadedApi();
	void SetLoadedApi(const Api& api);
}
