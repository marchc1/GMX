#include "gmx/server/lua_entity_functions.h"

#include "gmx/lua/userdata.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/entities.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <format>

namespace gmx::server
{
	namespace
	{
		using lua::lua_State;

		constexpr int Original = lua::UpvalueIndex(1);
		constexpr int VectorMetatable = lua::UpvalueIndex(2);

		const lua::Api& Lua()
		{
			return *lua::LoadedApi();
		}

		/// The stock function with this call's arguments. Its results replace them
		int CallOriginal(lua_State* L)
		{
			const auto& api = Lua();
			int arguments = api.gettop(L);
			api.pushvalue(L, Original);
			api.insert(L, 1);
			api.call(L, arguments, lua::MultipleReturns);
			return api.gettop(L);
		}

		std::optional<math::Vector3d> VectorArgument(lua_State* L, int index)
		{
			auto vector = lua::VectorRef::At(Lua(), L, index);
			if (!vector)
				return std::nullopt;
			return vector->Get();
		}

		auto PhysicsObjectOf(void* object)
		{
			return static_cast<vphysics::GamePhysicsObject*>(object);
		}

		/// After a stock position set: did it reach the physics object, as float? Then make it the double
		void SetPhysicsPosition(void* object, const math::Vector3d& target, bool teleport)
		{
			auto objects = vphysics::DoublePhysicsObjects();
			if (!objects || !object)
				return;

			auto pose = objects->GetPosition(PhysicsObjectOf(object));
			if (SameWithinFloat(mirror::Narrow(pose.position), target))
				objects->SetPosition(PhysicsObjectOf(object), target, pose.angles, teleport);
		}

		int EntityGetPos(lua_State* L)
		{
			auto handle = lua::EntityHandleAt(Lua(), L, 1);

			// a live entity whose origin is current: the stock one would only push that origin
			auto entities = TrackedEntities();
			auto live = (entities && handle) ? entities->FromHandle(*handle) : nullptr;
			if (live && Lua().gettop(L) == 1 && !entities->AbsTransformDirty(live))
			{
				lua::PushVector(Lua(), L, entities->Origin(live), VectorMetatable);
				return 1;
			}

			int results = CallOriginal(L);

			auto entity = (entities && handle) ? entities->FromHandle(*handle) : nullptr;
			auto vector = results >= 1 ? lua::VectorRef::At(Lua(), L, 1) : std::nullopt;
			if (entity && vector)
				vector->Set(entities->Origin(entity));
			return results;
		}

		int EntitySetPos(lua_State* L)
		{
			auto handle = lua::EntityHandleAt(Lua(), L, 1);
			auto target = VectorArgument(L, 2);
			int results = CallOriginal(L);

			auto entities = TrackedEntities();
			auto entity = (entities && handle) ? entities->FromHandle(*handle) : nullptr;
			if (!entity || !target)
				return results;

			// refused (unreasonable) or moved somewhere else by the game: the float has it
			if (SameWithinFloat(*entities->AbsOrigin(entity), *target))
				entities->AcceptOrigin(entity, *target);
			SetPhysicsPosition(entities->PhysicsObject(entity), *target, true);
			return results;
		}

		int PhysObjGetPos(lua_State* L)
		{
			auto object = lua::ValueAt(Lua(), L, 1);
			int results = CallOriginal(L);

			auto objects = vphysics::DoublePhysicsObjects();
			auto vector = results >= 1 ? lua::VectorRef::At(Lua(), L, 1) : std::nullopt;
			if (objects && object && vector)
				vector->Set(objects->GetPosition(PhysicsObjectOf(object)).position);
			return results;
		}

		int PhysObjSetPos(lua_State* L)
		{
			auto object = lua::ValueAt(Lua(), L, 1);
			auto target = VectorArgument(L, 2);
			bool teleport = Lua().toboolean(L, 3) != 0;
			int results = CallOriginal(L);

			if (target)
				SetPhysicsPosition(object, *target, teleport);
			return results;
		}

		/// Wraps metaName.field, and the same function wherever else the registry's tables hold it
		std::expected<void, std::string> Wrap(const lua::Api& api, lua_State* L, const char* metaName, const char* field,
			lua::CFunction wrapper)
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

			api.getfield(L, lua::RegistryIndex, "Vector");
			int vectorMetatable = api.gettop(L);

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
						api.pushvalue(L, original);
						api.pushvalue(L, vectorMetatable);
						api.pushcclosure(L, wrapper, 2);
						api.rawset(L, table);
					}
				}
				api.settop(L, table - 1);
			}

			api.settop(L, top);
			return {};
		}
	}

	std::expected<void, std::string> InstallEntityFunctions(const lua::Api& api, lua_State* L)
	{
		struct Wrapper
		{
			const char* meta;
			const char* field;
			lua::CFunction function;
		};
		constexpr Wrapper Wrappers[] = {
			{"Entity", "GetPos", EntityGetPos},
			{"Entity", "SetPos", EntitySetPos},
			{"PhysObj", "GetPos", PhysObjGetPos},
			{"PhysObj", "SetPos", PhysObjSetPos},
		};

		for (const auto& [meta, field, function] : Wrappers)
		{
			if (auto wrapped = Wrap(api, L, meta, field, function); !wrapped)
				return wrapped;
		}
		return {};
	}
}
