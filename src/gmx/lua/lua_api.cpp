#include "gmx/lua/lua_api.h"

#include <format>
#include <optional>

namespace gmx::lua
{
	namespace
	{
		std::optional<Api>& Loaded()
		{
			static std::optional<Api> api;
			return api;
		}

		template <class Fn>
		bool Resolve(const ModuleImage& image, const char* name, Fn& function, std::string& missing)
		{
			function = reinterpret_cast<Fn>(platform::FindExport(image, name));
			if (!function)
				missing += std::format(" {}", name);
			return function != nullptr;
		}
	}

	std::expected<Api, std::string> Api::Load(const ModuleImage& luaShared)
	{
		Api api;
		std::string missing;
		Resolve(luaShared, "lua_gettop", api.gettop, missing);
		Resolve(luaShared, "lua_settop", api.settop, missing);
		Resolve(luaShared, "lua_pushvalue", api.pushvalue, missing);
		Resolve(luaShared, "lua_insert", api.insert, missing);
		Resolve(luaShared, "lua_remove", api.remove, missing);
		Resolve(luaShared, "lua_type", api.type, missing);
		Resolve(luaShared, "lua_isnumber", api.isnumber, missing);
		Resolve(luaShared, "lua_tonumber", api.tonumber, missing);
		Resolve(luaShared, "lua_toboolean", api.toboolean, missing);
		Resolve(luaShared, "lua_tolstring", api.tolstring, missing);
		Resolve(luaShared, "lua_touserdata", api.touserdata, missing);
		Resolve(luaShared, "lua_iscfunction", api.iscfunction, missing);
		Resolve(luaShared, "lua_tocfunction", api.tocfunction, missing);
		Resolve(luaShared, "lua_topointer", api.topointer, missing);
		Resolve(luaShared, "lua_objlen", api.objlen, missing);
		Resolve(luaShared, "lua_pushnil", api.pushnil, missing);
		Resolve(luaShared, "lua_pushnumber", api.pushnumber, missing);
		Resolve(luaShared, "lua_pushboolean", api.pushboolean, missing);
		Resolve(luaShared, "lua_pushlightuserdata", api.pushlightuserdata, missing);
		Resolve(luaShared, "lua_pushstring", api.pushstring, missing);
		Resolve(luaShared, "lua_pushlstring", api.pushlstring, missing);
		Resolve(luaShared, "lua_pushcclosure", api.pushcclosure, missing);
		Resolve(luaShared, "lua_newuserdata", api.newuserdata, missing);
		Resolve(luaShared, "lua_getfield", api.getfield, missing);
		Resolve(luaShared, "lua_setfield", api.setfield, missing);
		Resolve(luaShared, "lua_rawget", api.rawget, missing);
		Resolve(luaShared, "lua_rawset", api.rawset, missing);
		Resolve(luaShared, "lua_rawseti", api.rawseti, missing);
		Resolve(luaShared, "lua_rawequal", api.rawequal, missing);
		Resolve(luaShared, "lua_createtable", api.createtable, missing);
		Resolve(luaShared, "lua_getmetatable", api.getmetatable, missing);
		Resolve(luaShared, "lua_setmetatable", api.setmetatable, missing);
		Resolve(luaShared, "lua_next", api.next, missing);
		Resolve(luaShared, "lua_call", api.call, missing);
		Resolve(luaShared, "lua_error", api.error, missing);
		Resolve(luaShared, "luaL_typerror", api.typerror, missing);
		Resolve(luaShared, "luaL_argerror", api.argerror, missing);
		Resolve(luaShared, "luaL_checknumber", api.checknumber, missing);
		Resolve(luaShared, "luaL_where", api.where, missing);
		Resolve(luaShared, "luaL_newstate", api.newstate, missing);
		Resolve(luaShared, "luaL_openlibs", api.openlibs, missing);
		Resolve(luaShared, "luaL_loadstring", api.loadstring, missing);
		Resolve(luaShared, "lua_pcall", api.pcall, missing);
		Resolve(luaShared, "lua_close", api.close, missing);

		if (!missing.empty())
			return std::unexpected(std::format("{} doesn't export{}", luaShared.name, missing));
		return api;
	}

	const Api* LoadedApi()
	{
		return Loaded() ? &*Loaded() : nullptr;
	}

	void SetLoadedApi(const Api& api)
	{
		Loaded().emplace(api);
	}
}
