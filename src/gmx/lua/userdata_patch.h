#pragma once

#include "gmx/patching/patch.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>

// Every Vector the game or a module makes goes through ILuaBase::NewUserdata(0x20), inlined Push_Vector copies
// included, and every VMatrix through NewUserdata(0x50). This makes those userdata big enough for GMX's doubles, and
// publishes the Lua API

namespace gmx::lua
{
	struct lua_State;

	struct UserdataSites
	{
		/// CLuaInterface::NewUserdata
		std::uintptr_t newUserdata = 0;
		/// Where CLuaInterface keeps its lua_State*
		std::ptrdiff_t stateOffset = 0;
		/// CLuaInterface's vtable slot for NewUserdata, where PushVector checks it before calling lua_newuserdata itself
		/// (GCC). Null where it always calls through the vtable
		const std::uintptr_t* redirectSlot = nullptr;

		static std::expected<UserdataSites, std::string> Locate(const ModuleImage& image);
	};

	/// The lua_State behind an ILuaInterface*. Null before lua_shared.dll has loaded
	lua_State* StateOf(void* luaInterface);

	class UserdataPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "lua vector userdata"; }
		std::string_view Module() const override { return "lua_shared.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
