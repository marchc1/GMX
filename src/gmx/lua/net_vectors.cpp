#include "gmx/lua/net_vectors.h"

#include "gmx/lua/userdata.h"
#include "gmx/server/lua_wrapping.h"

namespace gmx::lua
{
	namespace
	{
		namespace wrapping = server::wrapping;

		/// net[name], pushed
		bool PushNet(const Api& api, lua_State* L, const char* name)
		{
			api.getfield(L, GlobalsIndex, "net");
			if (api.type(L, -1) != Table)
			{
				api.settop(L, -2);
				return false;
			}
			api.getfield(L, -1, name);
			api.remove(L, -2);
			return api.type(L, -1) == Function;
		}

		int WriteVector(lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto vector = VectorRef::At(api, L, 1);
			if (!vector)
				return wrapping::CallOriginal(L);
			auto value = vector->Get();
			for (int axis = 0; axis < 3; ++axis)
			{
				if (!PushNet(api, L, "WriteDouble"))
					return 0;
				api.pushnumber(L, value[axis]);
				api.call(L, 1, 0);
			}
			return 0;
		}

		int ReadVector(lua_State* L)
		{
			const auto& api = wrapping::Lua();
			math::Vector3d value;
			for (int axis = 0; axis < 3; ++axis)
			{
				if (!PushNet(api, L, "ReadDouble"))
					return 0;
				api.call(L, 0, 1);
				value[axis] = api.tonumber(L, -1);
				api.settop(L, -2);
			}
			PushVector(api, L, value, wrapping::VectorMetatable);
			return 1;
		}
	}

	std::expected<void, std::string> InstallWideNetVectors(const Api& api, lua_State* L)
	{
		if (auto wrapped = wrapping::WrapLibrary(api, L, "net", "WriteVector", &WriteVector); !wrapped)
			return wrapped;
		return wrapping::WrapLibrary(api, L, "net", "ReadVector", &ReadVector);
	}
}
