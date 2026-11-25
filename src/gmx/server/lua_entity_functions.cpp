#include "gmx/server/lua_entity_functions.h"

#include "gmx/lua/userdata.h"
#include "gmx/math/transform.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/entities.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <algorithm>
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

		/// Replaces the argument at index
		void ReplaceVector(lua_State* L, int index, const math::Vector3d& value)
		{
			const auto& api = Lua();
			lua::PushVector(api, L, value, VectorMetatable);
			api.insert(L, index);
			api.remove(L, index + 1);
		}

		/// self:method(), its results left on the stack. False if there's no such method
		bool CallMethod(lua_State* L, const char* method, int results)
		{
			const auto& api = Lua();
			api.getfield(L, 1, method);
			if (api.type(L, -1) != lua::Function)
			{
				api.settop(L, -2);
				return false;
			}
			api.pushvalue(L, 1);
			api.call(L, 1, results);
			return true;
		}

		bool MethodIsTrue(lua_State* L, const char* method)
		{
			const auto& api = Lua();
			int top = api.gettop(L);
			bool result = CallMethod(L, method, 1) && api.toboolean(L, -1) != 0;
			api.settop(L, top);
			return result;
		}

		/// A stock PhysObj call taking a world position: far out, it's given the origin with the object's core
		/// moved by -position. Vphysics only uses the position minus the core's, which then comes out exact
		int RelativeToPosition(lua_State* L, int positionIndex, bool wakes)
		{
			auto object = lua::ValueAt(Lua(), L, 1);
			auto position = VectorArgument(L, positionIndex);
			auto objects = vphysics::DoublePhysicsObjects();
			bool forceGiven = positionIndex == 2 || VectorArgument(L, 2);
			if (!object || !position || !objects || !forceGiven || !vphysics::IsFar(*position))
				return CallOriginal(L);

			// waking puts it back into collision detection, which has to see it where it is
			if (wakes && MethodIsTrue(L, "IsMoveable"))
				CallMethod(L, "Wake", 0);

			ReplaceVector(L, positionIndex, {});
			auto relative = objects->RelativeTo(PhysicsObjectOf(object), *position);
			return CallOriginal(L);
		}

		int PhysObjApplyForceOffset(lua_State* L)
		{
			return RelativeToPosition(L, 3, true);
		}

		int PhysObjCalculateForceOffset(lua_State* L)
		{
			return RelativeToPosition(L, 3, false);
		}

		int PhysObjCalculateVelocityOffset(lua_State* L)
		{
			return RelativeToPosition(L, 3, false);
		}

		int PhysObjGetVelocityAtPoint(lua_State* L)
		{
			return RelativeToPosition(L, 2, false);
		}

		// SOLID_NONE, SOLID_BBOX, FSOLID_FORCE_WORLD_ALIGNED
		constexpr int SolidNone = 0;
		constexpr int SolidBox = 2;
		constexpr int ForceWorldAligned = 0x40;

		/// CCollisionProperty's collision space: the entity's frame, or world axes at its origin
		std::optional<math::Matrix3x4d> CollisionToWorld(lua_State* L, std::byte* entity)
		{
			const auto& api = Lua();
			int top = api.gettop(L);
			bool ok = CallMethod(L, "GetSolid", 1) && CallMethod(L, "GetSolidFlags", 1);
			int solid = ok ? static_cast<int>(api.tonumber(L, -2)) : SolidNone;
			int flags = ok ? static_cast<int>(api.tonumber(L, -1)) : 0;
			api.settop(L, top);
			if (!ok)
				return std::nullopt;

			auto entities = TrackedEntities();
			if (solid == SolidNone || solid == SolidBox || (flags & ForceWorldAligned))
				return math::AngleMatrix(math::Angle{}, entities->Origin(entity));
			return entities->ToWorld(entity);
		}

		/// self:method() for a local Vector
		std::optional<math::Vector3d> LocalVector(lua_State* L, const char* method)
		{
			const auto& api = Lua();
			int top = api.gettop(L);
			std::optional<math::Vector3d> vector;
			if (CallMethod(L, method, 1))
				vector = VectorArgument(L, -1);
			api.settop(L, top);
			return vector;
		}

		/// Our double result, if the stock float one agrees with it: the same calculation, just float
		template <class Compute>
		int AgreeingResult(lua_State* L, Compute compute)
		{
			return ReplacingResult(L, [&]() -> std::optional<math::Vector3d> {
				auto ours = compute();
				auto stock = VectorArgument(L, 1);
				if (!ours || !stock || !SameWithinFloat(mirror::Narrow(*stock), *ours))
					return std::nullopt;
				return ours;
			});
		}

		int EntityWorldSpaceCenter(lua_State* L)
		{
			auto entity = EntityArgument(L, 1);
			auto frame = entity ? CollisionToWorld(L, entity) : std::nullopt;
			auto center = frame ? LocalVector(L, "OBBCenter") : std::nullopt;
			return AgreeingResult(L, [&]() -> std::optional<math::Vector3d> {
				if (!center)
					return std::nullopt;
				return math::VectorTransform(*center, *frame);
			});
		}

		/// CCollisionProperty::CalcNearestPoint: the closest point of the collision box
		int EntityNearestPoint(lua_State* L)
		{
			auto entity = EntityArgument(L, 1);
			auto world = VectorArgument(L, 2);
			auto frame = (entity && world) ? CollisionToWorld(L, entity) : std::nullopt;
			auto mins = frame ? LocalVector(L, "OBBMins") : std::nullopt;
			auto maxs = frame ? LocalVector(L, "OBBMaxs") : std::nullopt;
			return AgreeingResult(L, [&]() -> std::optional<math::Vector3d> {
				if (!mins || !maxs)
					return std::nullopt;
				auto local = math::VectorITransform(*world, *frame);
				for (std::size_t i = 0; i < 3; ++i)
					local[i] = std::clamp(local[i], (*mins)[i], (*maxs)[i]);
				return math::VectorTransform(local, *frame);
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
			{"PhysObj", "ApplyForceOffset", PhysObjApplyForceOffset},
			{"PhysObj", "CalculateForceOffset", PhysObjCalculateForceOffset},
			{"PhysObj", "CalculateVelocityOffset", PhysObjCalculateVelocityOffset},
			{"PhysObj", "GetVelocityAtPoint", PhysObjGetVelocityAtPoint},
			{"Entity", "WorldSpaceCenter", EntityWorldSpaceCenter},
			{"Entity", "NearestPoint", EntityNearestPoint},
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
