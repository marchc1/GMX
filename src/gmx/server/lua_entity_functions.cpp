#include "gmx/server/lua_entity_functions.h"

#include "gmx/lua/userdata.h"
#include "gmx/math/transform.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/entities.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <cstdlib>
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

		/// After the stock call (it validates and brings the entity's matrix up to date), its Vector result in double
		template <class Compute>
		int ReplacingResult(lua_State* L, Compute compute)
		{
			int results = CallOriginal(L);
			auto vector = results >= 1 ? lua::VectorRef::At(Lua(), L, 1) : std::nullopt;
			if (!vector)
				return results;
			if (auto value = compute())
				vector->Set(*value);
			return results;
		}

		std::byte* EntityArgument(lua_State* L, int index)
		{
			auto handle = lua::EntityHandleAt(Lua(), L, index);
			auto entities = TrackedEntities();
			return (entities && handle) ? entities->FromHandle(*handle) : nullptr;
		}

		int EntityLocalToWorld(lua_State* L)
		{
			auto entity = EntityArgument(L, 1);
			auto local = VectorArgument(L, 2);
			return ReplacingResult(L, [&]() -> std::optional<math::Vector3d> {
				if (!entity || !local)
					return std::nullopt;
				return math::VectorTransform(*local, TrackedEntities()->ToWorld(entity));
			});
		}

		int EntityWorldToLocal(lua_State* L)
		{
			auto entity = EntityArgument(L, 1);
			auto world = VectorArgument(L, 2);
			return ReplacingResult(L, [&]() -> std::optional<math::Vector3d> {
				if (!entity || !world)
					return std::nullopt;
				return math::VectorITransform(*world, TrackedEntities()->ToWorld(entity));
			});
		}

		std::optional<math::Matrix3x4d> PhysicsToWorld(void* object)
		{
			auto objects = vphysics::DoublePhysicsObjects();
			if (!objects || !object)
				return std::nullopt;
			auto pose = objects->GetPosition(PhysicsObjectOf(object));
			return math::AngleMatrix(pose.angles, pose.position);
		}

		int PhysObjLocalToWorld(lua_State* L)
		{
			auto object = lua::ValueAt(Lua(), L, 1);
			auto local = VectorArgument(L, 2);
			return ReplacingResult(L, [&]() -> std::optional<math::Vector3d> {
				auto toWorld = PhysicsToWorld(object);
				if (!toWorld || !local)
					return std::nullopt;
				return math::VectorTransform(*local, *toWorld);
			});
		}

		int PhysObjWorldToLocal(lua_State* L)
		{
			auto object = lua::ValueAt(Lua(), L, 1);
			auto world = VectorArgument(L, 2);
			return ReplacingResult(L, [&]() -> std::optional<math::Vector3d> {
				auto toWorld = PhysicsToWorld(object);
				if (!toWorld || !world)
					return std::nullopt;
				return math::VectorITransform(*world, *toWorld);
			});
		}

		/// LocalToWorld(localPos, localAng, originPos, originAng): the position in double, the angle stock
		int GlobalLocalToWorld(lua_State* L)
		{
			auto local = VectorArgument(L, 1);
			auto origin = VectorArgument(L, 3);
			auto angles = lua::AngleAt(Lua(), L, 4);
			return ReplacingResult(L, [&]() -> std::optional<math::Vector3d> {
				if (!local || !origin || !angles)
					return std::nullopt;
				return math::VectorTransform(*local, math::AngleMatrix(*angles, *origin));
			});
		}

		/// WorldToLocal(worldPos, worldAng, originPos, originAng)
		int GlobalWorldToLocal(lua_State* L)
		{
			auto world = VectorArgument(L, 1);
			auto origin = VectorArgument(L, 3);
			auto angles = lua::AngleAt(Lua(), L, 4);
			return ReplacingResult(L, [&]() -> std::optional<math::Vector3d> {
				if (!world || !origin || !angles)
					return std::nullopt;
				return math::VectorITransform(*world, math::AngleMatrix(*angles, *origin));
			});
		}

		/// "x y z" as UTIL_StringToVector reads it, all three or nothing
		std::optional<math::Vector3d> ParseVector(const char* text)
		{
			math::Vector3d parsed;
			for (std::size_t i = 0; i < 3; ++i)
			{
				char* end = nullptr;
				parsed[i] = std::strtod(text, &end);
				if (end == text)
					return std::nullopt;
				text = end;
			}
			return parsed;
		}

		/// Keeps what the game will parse into floats: constraints are placed by keyvalues
		int EntitySetKeyValue(lua_State* L)
		{
			const auto& api = Lua();
			auto entity = EntityArgument(L, 1);
			std::optional<std::string> key;
			std::optional<math::Vector3d> vector;
			std::optional<double> number;
			if (api.type(L, 2) == lua::String)
				key = api.tolstring(L, 2, nullptr);
			if (api.type(L, 3) == lua::Number)
				number = api.tonumber(L, 3);
			else if (api.type(L, 3) == lua::String)
			{
				const char* text = api.tolstring(L, 3, nullptr);
				vector = ParseVector(text);
				char* end = nullptr;
				double value = std::strtod(text, &end);
				if (!vector && end != text)
					number = value;
			}

			int results = CallOriginal(L);
			auto entities = TrackedEntities();
			if (entities && entity && key)
			{
				if (vector)
					entities->KeyValuesFor(entity).Set(*key, *vector);
				else if (number)
					entities->KeyValuesFor(entity).Set(*key, *number);
			}
			return results;
		}

		void PushWrapper(const lua::Api& api, lua_State* L, int original, lua::CFunction wrapper)
		{
			api.pushvalue(L, original);
			api.getfield(L, lua::RegistryIndex, "Vector");
			api.pushcclosure(L, wrapper, 2);
		}

		std::expected<void, std::string> WrapGlobal(const lua::Api& api, lua_State* L, const char* name, lua::CFunction wrapper)
		{
			int top = api.gettop(L);
			api.getfield(L, lua::GlobalsIndex, name);
			if (api.type(L, -1) != lua::Function)
			{
				api.settop(L, top);
				return std::unexpected(std::format("no global {}", name));
			}
			PushWrapper(api, L, api.gettop(L), wrapper);
			api.setfield(L, lua::GlobalsIndex, name);
			api.settop(L, top);
			return {};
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
						PushWrapper(api, L, original, wrapper);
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
			{"Entity", "LocalToWorld", EntityLocalToWorld},
			{"Entity", "WorldToLocal", EntityWorldToLocal},
			{"Entity", "SetKeyValue", EntitySetKeyValue},
			{"PhysObj", "GetPos", PhysObjGetPos},
			{"PhysObj", "SetPos", PhysObjSetPos},
			{"PhysObj", "LocalToWorld", PhysObjLocalToWorld},
			{"PhysObj", "WorldToLocal", PhysObjWorldToLocal},
		};

		for (const auto& [meta, field, function] : Wrappers)
		{
			if (auto wrapped = Wrap(api, L, meta, field, function); !wrapped)
				return wrapped;
		}

		for (auto [name, function] : {std::pair{"LocalToWorld", &GlobalLocalToWorld}, std::pair{"WorldToLocal", &GlobalWorldToLocal}})
		{
			if (auto wrapped = WrapGlobal(api, L, name, function); !wrapped)
				return wrapped;
		}
		return {};
	}
}
