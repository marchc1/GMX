#include "gmx/server/lua_wrapping.h"

#include "gmx/lua/lua_calls_patch.h"
#include "gmx/lua/userdata.h"

#include <format>

namespace gmx::server::wrapping
{
	namespace
	{
		void PushWrapper(const lua::Api& api, lua::lua_State* L, int original, lua::CFunction wrapper, const void* data = nullptr)
		{
			api.pushvalue(L, original);
			api.getfield(L, lua::RegistryIndex, "Vector");
			if (!data)
				return api.pushcclosure(L, wrapper, 2);
			api.pushlightuserdata(L, const_cast<void*>(data));
			api.pushcclosure(L, wrapper, 3);
		}

		/// Replaces table[field] (table at an absolute index) with a wrapper of what it holds
		std::expected<void, std::string> WrapField(const lua::Api& api, lua::lua_State* L, int table, const char* field,
			lua::CFunction wrapper, std::string_view what, const void* data = nullptr)
		{
			api.getfield(L, table, field);
			if (api.type(L, -1) != lua::Function)
				return std::unexpected(std::format("no {}", what));
			PushWrapper(api, L, api.gettop(L), wrapper, data);
			api.setfield(L, table, field);
			return {};
		}
	}

	const lua::Api& Lua()
	{
		return *lua::LoadedApi();
	}

	int CallOriginal(lua::lua_State* L)
	{
		const auto& api = Lua();
		int arguments = api.gettop(L);
		api.pushvalue(L, Original);
		api.insert(L, 1);
		api.call(L, arguments, lua::MultipleReturns);
		return api.gettop(L);
	}

	bool CallOriginalInFrame(lua::lua_State* L, int& results)
	{
		const auto& api = Lua();
		int arguments = api.gettop(L);
		api.pushvalue(L, Original);
		api.insert(L, 1);
		if (lua::PCallInFrame(L, arguments, lua::MultipleReturns) != 0)
			return false;
		results = api.gettop(L);
		return true;
	}

	std::optional<math::Vector3d> VectorArgument(lua::lua_State* L, int index)
	{
		auto vector = lua::VectorRef::At(Lua(), L, index);
		if (!vector)
			return std::nullopt;
		return vector->Get();
	}

	void ReplaceVector(lua::lua_State* L, int index, const math::Vector3d& value)
	{
		const auto& api = Lua();
		lua::PushVector(api, L, value, VectorMetatable);
		api.insert(L, index);
		api.remove(L, index + 1);
	}

	bool CallMethod(lua::lua_State* L, const char* method, int results)
	{
		return CallMethodOn(L, 1, method, results);
	}

	bool CallMethodOn(lua::lua_State* L, int self, const char* method, int results)
	{
		const auto& api = Lua();
		api.getfield(L, self, method);
		if (api.type(L, -1) != lua::Function)
		{
			api.settop(L, -2);
			return false;
		}
		api.pushvalue(L, self);
		api.call(L, 1, results);
		return true;
	}

	bool MethodIsTrue(lua::lua_State* L, const char* method)
	{
		const auto& api = Lua();
		int top = api.gettop(L);
		bool result = CallMethod(L, method, 1) && api.toboolean(L, -1) != 0;
		api.settop(L, top);
		return result;
	}

	std::optional<math::Vector3d> VectorField(lua::lua_State* L, int table, const char* field)
	{
		const auto& api = Lua();
		if (api.type(L, table) != lua::Table)
			return std::nullopt;
		int top = api.gettop(L);
		api.getfield(L, table, field);
		auto vector = VectorArgument(L, -1);
		api.settop(L, top);
		return vector;
	}

	std::expected<void, std::string> Wrap(const lua::Api& api, lua::lua_State* L, const char* metaName, const char* field,
		lua::CFunction wrapper)
	{
		return WrapWith(api, L, metaName, field, wrapper, nullptr);
	}

	std::expected<void, std::string> WrapWith(const lua::Api& api, lua::lua_State* L, const char* metaName, const char* field,
		lua::CFunction wrapper, const void* data)
	{
		int top = api.gettop(L);
		api.getfield(L, lua::RegistryIndex, metaName);
		if (api.type(L, -1) != lua::Table)
		{
			api.settop(L, top);
			return std::unexpected(std::format("no {} metatable", metaName));
		}

		api.pushstring(L, field);
		api.rawget(L, -2);
		int original = api.gettop(L);
		if (api.type(L, original) != lua::Function)
		{
			api.settop(L, top);
			return std::unexpected(std::format("no {}:{}", metaName, field));
		}

		api.pushnil(L);
		while (api.next(L, lua::RegistryIndex))
		{
			int table = api.gettop(L);
			if (api.type(L, table) == lua::Table)
			{
				api.pushstring(L, field);
				api.rawget(L, table);
				bool same = api.rawequal(L, -1, original) != 0;
				api.settop(L, table);
				if (same)
				{
					api.pushstring(L, field);
					PushWrapper(api, L, original, wrapper, data);
					api.rawset(L, table);
				}
			}
			api.settop(L, table - 1);
		}

		api.settop(L, top);
		return {};
	}

	std::expected<void, std::string> WrapGlobal(const lua::Api& api, lua::lua_State* L, const char* name, lua::CFunction wrapper)
	{
		int top = api.gettop(L);
		auto wrapped = WrapField(api, L, lua::GlobalsIndex, name, wrapper, std::format("global {}", name));
		api.settop(L, top);
		return wrapped;
	}

	std::expected<void, std::string> WrapGlobalWith(const lua::Api& api, lua::lua_State* L, const char* name, lua::CFunction wrapper,
		const void* data)
	{
		int top = api.gettop(L);
		auto wrapped = WrapField(api, L, lua::GlobalsIndex, name, wrapper, std::format("global {}", name), data);
		api.settop(L, top);
		return wrapped;
	}

	std::expected<void, std::string> WrapLibrary(const lua::Api& api, lua::lua_State* L, const char* library, const char* field,
		lua::CFunction wrapper)
	{
		return WrapLibraryWith(api, L, library, field, wrapper, nullptr);
	}

	std::expected<void, std::string> WrapLibraryWith(const lua::Api& api, lua::lua_State* L, const char* library, const char* field,
		lua::CFunction wrapper, const void* data)
	{
		int top = api.gettop(L);
		api.getfield(L, lua::GlobalsIndex, library);
		if (api.type(L, -1) != lua::Table)
		{
			api.settop(L, top);
			return std::unexpected(std::format("no {} library", library));
		}
		auto wrapped = WrapField(api, L, api.gettop(L), field, wrapper, std::format("{}.{}", library, field), data);
		api.settop(L, top);
		return wrapped;
	}
}
