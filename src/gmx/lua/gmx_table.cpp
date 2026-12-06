#include "gmx/lua/gmx_table.h"

namespace gmx::lua
{
	void InstallGmxTable(const Api& api, lua_State* L)
	{
		int top = api.gettop(L);
		api.getfield(L, GlobalsIndex, "gmx");
		if (api.type(L, -1) != Table)
		{
			api.createtable(L, 0, 0);
			api.setfield(L, GlobalsIndex, "gmx");
		}
		api.settop(L, top);
	}
}
