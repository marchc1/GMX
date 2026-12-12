#include "gmx/server/lua_entity_functions.h"

#include "gmx/engine/double_queries.h"
#include "gmx/lua/userdata.h"
#include "gmx/math/transform.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/entities.h"
#include "gmx/server/lua_wrapping.h"
#include "gmx/server/stored_positions.h"
#include "gmx/server/movement_patch.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <format>

namespace gmx::server
{
	namespace
	{
		using lua::lua_State;
		using namespace wrapping;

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
			auto entities = TrackedEntities();
			auto before = (entities && handle) ? entities->FromHandle(*handle) : nullptr;
			// what the teleport moves along with the entity (its physics, a player's shadow) wants the double too
			if (before && target)
				entities->ExpectOrigin(before, *target);
			int results = CallOriginal(L);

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
			auto object = lua::ValueAt(Lua(), L, 1, lua::TypePhysObj);
			int results = CallOriginal(L);

			auto objects = vphysics::DoublePhysicsObjects();
			auto vector = results >= 1 ? lua::VectorRef::At(Lua(), L, 1) : std::nullopt;
			if (objects && object && vector)
				vector->Set(objects->GetPosition(PhysicsObjectOf(object)).position);
			return results;
		}

		int PhysObjSetPos(lua_State* L)
		{
			auto object = lua::ValueAt(Lua(), L, 1, lua::TypePhysObj);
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

		/// GetLocalPos and GetNetworkOrigin: with no parent, the origin
		int EntityLocalOrigin(lua_State* L)
		{
			auto entity = EntityArgument(L, 1);
			int results = CallOriginal(L);
			auto entities = TrackedEntities();
			auto vector = results >= 1 ? lua::VectorRef::At(Lua(), L, 1) : std::nullopt;
			if (entity && vector && !entities->HasParent(entity) && mirror::SameBits(vector->Floats(), *entities->AbsOrigin(entity)))
				vector->Set(entities->Origin(entity));
			return results;
		}

		int EntitySetLocalPos(lua_State* L)
		{
			auto handle = lua::EntityHandleAt(Lua(), L, 1);
			auto entity = EntityArgument(L, 1);
			auto target = VectorArgument(L, 2);
			auto entities = TrackedEntities();
			bool world = entity && target && !entities->HasParent(entity);
			if (world)
				entities->ExpectOrigin(entity, *target);
			int results = CallOriginal(L);
			if (world && entities->FromHandle(*handle) == entity && SameWithinFloat(*entities->AbsOrigin(entity), *target))
				entities->AcceptOrigin(entity, *target);
			return results;
		}

		/// The doubles kept for the surrounding bounds, while the game still has their floats
		int EntityGetSurroundingBounds(lua_State* L)
		{
			auto entity = EntityArgument(L, 1);
			int results = CallOriginal(L);
			auto entities = TrackedEntities();
			auto bounds = entity && entities ? entities->SurroundingBoundsOf(entity) : nullptr;
			auto mins = results >= 2 ? lua::VectorRef::At(Lua(), L, 1) : std::nullopt;
			auto maxs = results >= 2 ? lua::VectorRef::At(Lua(), L, 2) : std::nullopt;
			if (bounds && mins && maxs && mirror::SameBits(mins->Floats(), bounds->mins) && mirror::SameBits(maxs->Floats(), bounds->maxs))
			{
				mins->Set(bounds->doubleMins);
				maxs->Set(bounds->doubleMaxs);
			}
			return results;
		}

		/// An NPC position setter: the AI stores the float, and the double is kept beside it. data: the Vector's index
		int NpcStoredSetter(lua_State* L)
		{
			auto index = static_cast<int>(reinterpret_cast<std::uintptr_t>(Lua().touserdata(L, Data)));
			auto entity = EntityArgument(L, 1);
			auto value = VectorArgument(L, index);
			int results = CallOriginal(L);
			if (entity && value && vphysics::IsFar(*value))
				StoredPositions::KeepMatching(entity, *value);
			return results;
		}

		/// ...and a getter gives it back
		int NpcStoredGetter(lua_State* L)
		{
			auto entity = EntityArgument(L, 1);
			int results = CallOriginal(L);
			auto vector = results >= 1 ? lua::VectorRef::At(Lua(), L, 1) : std::nullopt;
			if (entity && vector)
			{
				if (auto kept = StoredPositions::MatchingKept(entity, vector->Floats()))
					vector->Set(*kept);
			}
			return results;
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
			auto object = lua::ValueAt(Lua(), L, 1, lua::TypePhysObj);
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
			auto object = lua::ValueAt(Lua(), L, 1, lua::TypePhysObj);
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

		/// A stock PhysObj call taking a world position: far out, it's given the origin with the object's core
		/// moved by -position. Vphysics only uses the position minus the core's, which then comes out exact
		int RelativeToPosition(lua_State* L, int positionIndex, bool wakes)
		{
			auto object = lua::ValueAt(Lua(), L, 1, lua::TypePhysObj);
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

		/// The shadow controller is given the float of the target; this says what double it stands for
		int PhysObjUpdateShadow(lua_State* L)
		{
			auto target = VectorArgument(L, 2);
			if (!target || !vphysics::IsFar(*target))
				return CallOriginal(L);
			std::array targets{*target};
			engine::DoubleQuery query(targets);
			return CallOriginal(L);
		}

		/// Shadow control only uses the target minus the core's position: far out it's given a copy of the params
		/// with the target at the origin while the core is moved by -target. Not when it may teleport, which it
		/// would do to the origin
		int PhysObjComputeShadowControl(lua_State* L)
		{
			const auto& api = Lua();
			auto object = lua::ValueAt(api, L, 1, lua::TypePhysObj);
			auto target = VectorField(L, 2, "pos");
			auto objects = vphysics::DoublePhysicsObjects();
			if (!object || !target || !objects || !vphysics::IsFar(*target))
				return CallOriginal(L);

			api.getfield(L, 2, "teleportdistance");
			double teleport = api.type(L, -1) == lua::Number ? api.tonumber(L, -1) : 0.0;
			api.settop(L, -2);
			if (teleport > 0.0)
				return CallOriginal(L);

			api.createtable(L, 0, 0);
			int copy = api.gettop(L);
			api.pushnil(L);
			while (api.next(L, 2))
			{
				api.pushvalue(L, -2);
				api.insert(L, -2);
				api.rawset(L, copy);
			}
			lua::PushVector(api, L, {}, VectorMetatable);
			api.setfield(L, copy, "pos");
			api.insert(L, 2);
			api.remove(L, 3);

			auto relative = objects->RelativeTo(PhysicsObjectOf(object), *target);
			return CallOriginal(L);
		}

		// SOLID_NONE, SOLID_BBOX, FSOLID_FORCE_WORLD_ALIGNED
		constexpr int SolidNone = 0;
		constexpr int SolidBox = 2;
		constexpr int ForceWorldAligned = 0x40;

		/// Whether the stock float result can't be vanilla's: the entity's double isn't its float, or it's far
		bool NeedsDouble(std::byte* entity)
		{
			auto entities = TrackedEntities();
			if (!entities || !entities->Origins().Tracks(entities->AbsOrigin(entity)))
				return false;
			auto origin = entities->Origin(entity);
			return vphysics::IsFar(origin) || math::Vector3d(mirror::Narrow(origin)) != origin;
		}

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
			auto frame = (entity && NeedsDouble(entity)) ? CollisionToWorld(L, entity) : std::nullopt;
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
			auto frame = (entity && world && NeedsDouble(entity)) ? CollisionToWorld(L, entity) : std::nullopt;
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


		int MoveDataGetOrigin(lua_State* L)
		{
			auto move = lua::ValueAt(Lua(), L, 1, lua::TypeMoveData);
			int results = CallOriginal(L);
			auto vector = results >= 1 ? lua::VectorRef::At(Lua(), L, 1) : std::nullopt;
			if (!move || !vector)
				return results;
			// mid-move the float is relative to the move's frame
			if (auto frame = MoveFrame(move))
				vector->Set(*frame + math::Vector3d(vector->Floats()));
			else if (auto origin = MoveOrigin(move))
				vector->Set(*origin);
			return results;
		}

		int MoveDataSetOrigin(lua_State* L)
		{
			auto move = lua::ValueAt(Lua(), L, 1, lua::TypeMoveData);
			auto target = VectorArgument(L, 2);
			auto frame = move ? MoveFrame(move) : std::nullopt;
			if (frame && target)
				ReplaceVector(L, 2, *target - *frame);
			int results = CallOriginal(L);
			if (move && target && !frame && vphysics::IsFar(*target))
				SetMoveOrigin(move, *target);
			return results;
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
			// vehicles have their own
			{"Vehicle", "SetPos", EntitySetPos},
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
			{"PhysObj", "UpdateShadow", PhysObjUpdateShadow},
			{"PhysObj", "ComputeShadowControl", PhysObjComputeShadowControl},
			{"Entity", "WorldSpaceCenter", EntityWorldSpaceCenter},
			{"Entity", "GetLocalPos", EntityLocalOrigin},
			{"Entity", "GetNetworkOrigin", EntityLocalOrigin},
			{"Entity", "SetLocalPos", EntitySetLocalPos},
			// sets m_vecOrigin too, as SetLocalPos does
			{"Entity", "SetNetworkOrigin", EntitySetLocalPos},
			{"Entity", "NearestPoint", EntityNearestPoint},
			{"Entity", "GetSurroundingBounds", EntityGetSurroundingBounds},
			{"CMoveData", "GetOrigin", MoveDataGetOrigin},
			{"CMoveData", "SetOrigin", MoveDataSetOrigin},
		};

		for (const auto& [meta, field, function] : Wrappers)
		{
			if (auto wrapped = Wrap(api, L, meta, field, function); !wrapped)
				return wrapped;
		}

		for (auto [field, index] : {std::pair{"SetLastPosition", 2}, std::pair{"NavSetGoalPos", 2}, std::pair{"UpdateEnemyMemory", 3}})
		{
			if (auto wrapped = WrapWith(api, L, "NPC", field, NpcStoredSetter, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(index))); !wrapped)
				return wrapped;
		}
		for (auto field : {"GetLastPosition", "GetEnemyLastKnownPos", "GetEnemyLastSeenPos"})
		{
			if (auto wrapped = Wrap(api, L, "NPC", field, NpcStoredGetter); !wrapped)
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
