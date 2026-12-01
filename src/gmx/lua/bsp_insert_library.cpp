#include "gmx/lua/bsp_insert_library.h"

#include "gmx/engine/chunk_streaming.h"
#include "gmx/lua/userdata.h"

#include <cmath>
#include <optional>
#include <string_view>

namespace gmx::lua
{
	namespace
	{
		const Api* api_ = nullptr;
		const BspInsertPreviewHooks* preview_ = nullptr;

		const Api& L_()
		{
			return *api_;
		}

		std::string_view StringArg(lua_State* L, int index)
		{
			if (L_().type(L, index) != String)
				L_().typerror(L, index, "string");
			std::size_t size = 0;
			const char* text = L_().tolstring(L, index, &size);
			return {text, size};
		}

		math::Vector3d VectorArg(lua_State* L, int index)
		{
			auto vector = VectorRef::At(L_(), L, index);
			if (!vector)
				L_().typerror(L, index, "Vector");
			return vector->Get();
		}

		int TurnsArg(lua_State* L, int index)
		{
			if (L_().type(L, index) <= Nil)
				return 0;
			double turns = L_().checknumber(L, index);
			if (turns != std::floor(turns) || turns < 0.0 || turns > 3.0)
				L_().argerror(L, index, "quarter turns: 0, 1, 2 or 3");
			return static_cast<int>(turns);
		}

		void PushVector3(lua_State* L, const math::Vector3d& value)
		{
			const auto& api = L_();
			api.getfield(L, RegistryIndex, "Vector");
			PushVector(api, L, value, -1);
			api.remove(L, -2);
		}

		int Fail(lua_State* L, const std::string& why)
		{
			L_().pushnil(L);
			L_().pushlstring(L, why.data(), why.size());
			return 2;
		}

		int Maps(lua_State* L)
		{
			auto names = engine::BspInsertMapNames();
			L_().createtable(L, static_cast<int>(names.size()), 0);
			for (std::size_t i = 0; i < names.size(); ++i)
			{
				L_().pushlstring(L, names[i].data(), names[i].size());
				L_().rawseti(L, -2, static_cast<int>(i + 1));
			}
			return 1;
		}

		int Bounds(lua_State* L)
		{
			auto bounds = engine::BspInsertMapBounds(StringArg(L, 1));
			if (!bounds)
				return Fail(L, bounds.error());
			PushVector3(L, bounds->min);
			PushVector3(L, bounds->max);
			return 2;
		}

		int Place(lua_State* L)
		{
			std::string id(StringArg(L, 1));
			auto map = StringArg(L, 2);
			auto origin = VectorArg(L, 3);
			auto placed = engine::PlaceBspInsert(id, map, origin, TurnsArg(L, 4));
			if (!placed)
				return Fail(L, placed.error());
			L_().pushboolean(L, 1);
			return 1;
		}

		int Remove(lua_State* L)
		{
			L_().pushboolean(L, engine::RemoveBspInsert(StringArg(L, 1)) ? 1 : 0);
			return 1;
		}

		int Clear(lua_State*)
		{
			engine::ClearBspInserts();
			return 0;
		}

		int List(lua_State* L)
		{
			auto bspInserts = engine::PlacedBspInserts();
			L_().createtable(L, static_cast<int>(bspInserts.size()), 0);
			for (std::size_t i = 0; i < bspInserts.size(); ++i)
			{
				const auto& bspInsert = bspInserts[i];
				L_().createtable(L, 0, 4);
				L_().pushlstring(L, bspInsert.id.data(), bspInsert.id.size());
				L_().setfield(L, -2, "id");
				L_().pushlstring(L, bspInsert.map.data(), bspInsert.map.size());
				L_().setfield(L, -2, "map");
				PushVector3(L, bspInsert.origin);
				L_().setfield(L, -2, "origin");
				L_().pushnumber(L, bspInsert.quarterTurns);
				L_().setfield(L, -2, "turns");
				L_().rawseti(L, -2, static_cast<int>(i + 1));
			}
			return 1;
		}

		int Preview(lua_State* L)
		{
			if (!preview_)
				return 0;
			if (L_().type(L, 1) <= Nil)
			{
				preview_->hide();
				return 0;
			}
			std::string map(StringArg(L, 1));
			preview_->show(map, VectorArg(L, 2), TurnsArg(L, 3));
			return 0;
		}
	}

	std::expected<void, std::string> InstallBspInsertLibrary(const Api& api, lua_State* L, const BspInsertPreviewHooks* preview)
	{
		api_ = &api;
		if (preview)
			preview_ = preview;
		int top = api.gettop(L);
		api.getfield(L, GlobalsIndex, "gmx");
		if (api.type(L, -1) != Table)
		{
			api.settop(L, top);
			api.createtable(L, 0, 1);
			api.pushvalue(L, -1);
			api.setfield(L, GlobalsIndex, "gmx");
		}
		api.createtable(L, 0, 8);
		const std::pair<const char*, CFunction> functions[] = {
			{"Maps", &Maps},
			{"Bounds", &Bounds},
			{"Place", &Place},
			{"Remove", &Remove},
			{"Clear", &Clear},
			{"List", &List},
		};
		for (auto [name, function] : functions)
		{
			api.pushcclosure(L, function, 0);
			api.setfield(L, -2, name);
		}
		if (preview)
		{
			api.pushcclosure(L, &Preview, 0);
			api.setfield(L, -2, "Preview");
		}
		api.setfield(L, -2, "islands");
		api.settop(L, top);
		return {};
	}
}
