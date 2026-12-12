#include "gmx/server/lua_frame_functions.h"

#include "gmx/lua/userdata.h"
#include "gmx/mirror/mirror.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/entities.h"
#include "gmx/server/entity_frame.h"
#include "gmx/server/lua_wrapping.h"
#include "gmx/vphysics/constraint_frames.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

namespace gmx::server
{
	namespace
	{
		using lua::lua_State;
		using namespace wrapping;

		constexpr std::uint32_t Arg(int n)
		{
			return 1u << n;
		}

		constexpr std::uint32_t Args(std::initializer_list<int> list)
		{
			std::uint32_t bits = 0;
			for (int n : list)
				bits |= Arg(n);
			return bits;
		}

		constexpr int MaxArguments = 16;
		constexpr std::array<const char*, 4> PointFields = {"Pos", "HitPos", "StartPos", "Src"};

		// what their Spawn builds (ragdoll bones, vehicle wheels) is worked out from the entity's floats. Others, like
		// constraints, go through GMX's own double paths and stay stock
		constexpr const char* BuiltFromBones[] = {"CRagdollProp", "CPropVehicle", nullptr};

		const FramedFunction Functions[] = {
			{.meta = "Entity", .name = "Spawn", .classes = BuiltFromBones},
			{.meta = "Entity", .name = "Activate", .classes = BuiltFromBones},
			{.meta = "Entity", .name = "EyePos", .results = Arg(1)},
			{.meta = "Entity", .name = "BodyTarget", .points = Arg(2), .results = Arg(1)},
			{.meta = "Entity", .name = "HeadTarget", .points = Arg(2), .results = Arg(1)},
			{.meta = "Entity", .name = "GetAttachment", .fields = true},
			{.meta = "Entity", .name = "GetBonePosition", .results = Arg(1)},
			{.meta = "Entity", .name = "GetBoneMatrix"},
			{.meta = "Entity", .name = "GetWorldTransformMatrix"},
			{.meta = "Entity", .name = "WorldSpaceAABB", .results = Args({1, 2})},
			{.meta = "Entity", .name = "IsPointInBounds", .points = Arg(2)},
			{.meta = "Entity", .name = "VisibleVec", .points = Arg(2)},
			{.meta = "Entity", .name = "Visible", .entities = Arg(2)},
			{.meta = "Entity", .name = "IsLineOfSightClear", .points = Arg(2), .entities = Arg(2)},
			{.meta = "Entity", .name = "PointAtEntity", .entities = Arg(2)},
			{.meta = "Entity", .name = "IsInWorld"},
			{.meta = "Entity", .name = "SetCollisionBoundsWS", .points = Args({2, 3})},
			{.meta = "Player", .name = "GetShootPos", .results = Arg(1)},
			{.meta = "Entity", .name = "FireBullets", .tables = Arg(2)},
			{.meta = "NPC", .name = "GetShootPos", .results = Arg(1)},
			{.meta = "Vehicle", .name = "GetPassengerSeatPoint", .results = Arg(1)},
			{.meta = "Vehicle", .name = "GetVehicleViewPosition", .results = Arg(1)},
			{.meta = "Vehicle", .name = "CheckExitPoint", .results = Arg(1)},
			{.library = "util", .name = "IsInWorld", .points = Arg(1), .atSelf = false},
			{.meta = "CLuaLocomotion", .name = "Approach", .points = Arg(2), .locomotion = true},
			{.meta = "CLuaLocomotion", .name = "FaceTowards", .points = Arg(2), .locomotion = true},
			{.meta = "CLuaLocomotion", .name = "JumpAcrossGap", .points = Args({2, 3}), .locomotion = true},
			{.meta = "NextBot", .name = "GetRangeTo", .points = Arg(2), .entities = Arg(2)},
			{.meta = "NextBot", .name = "GetRangeSquaredTo", .points = Arg(2), .entities = Arg(2)},
			{.library = "util", .name = "BlastDamage", .points = Arg(3), .atSelf = false, .reportsOrigin = true},
			{.library = "util", .name = "BlastDamageInfo", .points = Arg(2), .atSelf = false},
			{.library = "util", .name = "DistanceToLine", .points = Args({1, 2, 3}), .results = Arg(2), .atSelf = false},
			{.library = "util", .name = "IntersectRayWithOBB", .points = Args({1, 3}), .results = Arg(1), .atSelf = false},
			{.library = "util", .name = "IntersectRayWithPlane", .points = Args({1, 3}), .results = Arg(1), .atSelf = false},
			{.library = "util", .name = "IntersectRayWithSphere", .points = Args({1, 3}), .atSelf = false},
			{.library = "util", .name = "IntersectRayWithTriangle", .points = Args({1, 3, 4, 5}), .results = Arg(1), .atSelf = false},
			{.library = "util", .name = "IsBoxIntersectingBox", .points = Args({1, 2, 3, 4}), .atSelf = false},
			{.library = "util", .name = "IsBoxIntersectingSphere", .points = Args({1, 2, 3}), .atSelf = false},
			{.library = "util", .name = "IsOBBIntersectingOBB", .points = Args({1, 5}), .atSelf = false},
			{.library = "util", .name = "IsPointInCone", .points = Args({1, 2}), .atSelf = false},
			{.library = "util", .name = "IsRayIntersectingRay", .points = Args({1, 2, 3, 4}), .atSelf = false},
			{.library = "util", .name = "IsSphereIntersectingCone", .points = Args({1, 3}), .atSelf = false},
			{.library = "util", .name = "IsSphereIntersectingSphere", .points = Args({1, 3}), .atSelf = false},
		};

		std::byte* EntityArgument(lua_State* L, int index)
		{
			auto handle = lua::EntityHandleAt(Lua(), L, index);
			auto entities = TrackedEntities();
			return (entities && handle) ? entities->FromHandle(*handle) : nullptr;
		}

		/// Past the stock world. Nearer than that stock is left to answer, as vanilla does
		bool Lossy(const math::Vector3d& p)
		{
			return vphysics::IsFar(p);
		}

		bool Has(std::uint32_t bits, int n)
		{
			return (bits & Arg(n)) != 0;
		}

		/// A result relative to the frame, put back. Some come from a cache filled earlier and are in world space already
		void Convert(const lua::VectorRef& vector, const EntityFrame& frame)
		{
			auto floats = vector.Floats();
			auto largest = std::max({std::abs(frame.Origin().x), std::abs(frame.Origin().y), std::abs(frame.Origin().z)});
			if (std::max({std::abs(floats.x), std::abs(floats.y), std::abs(floats.z)}) > largest * 0.5)
				return;
			vector.Set(frame.Absolute(floats));
		}

		void ConvertResult(lua_State* L, int index, const EntityFrame& frame, bool point, bool fields)
		{
			const auto& api = Lua();
			if (auto matrix = lua::MatrixRef::At(api, L, index))
			{
				auto relative = mirror::Narrow(matrix->Translation());
				auto largest = std::max({std::abs(frame.Origin().x), std::abs(frame.Origin().y), std::abs(frame.Origin().z)});
				if (std::max({std::abs(relative.x), std::abs(relative.y), std::abs(relative.z)}) <= largest * 0.5)
					matrix->SetTranslation(frame.Absolute(relative));
				return;
			}
			if (point)
			{
				if (auto vector = lua::VectorRef::At(api, L, index))
					Convert(*vector, frame);
			}
			if (fields && api.type(L, index) == lua::Table)
			{
				for (const char* field : PointFields)
				{
					api.getfield(L, index, field);
					if (auto vector = lua::VectorRef::At(api, L, -1))
						Convert(*vector, frame);
					api.settop(L, -2);
				}
			}
		}

		// INextBotComponent::m_bot
		constexpr std::ptrdiff_t ComponentBot = 0x10;

		/// The nextbot a CLuaLocomotion belongs to
		std::byte* LocomotionBot(lua_State* L, int index)
		{
			// the userdata holds a pointer to the CLuaLocomotion
			auto* slot = static_cast<std::byte**>(lua::ValueAt(Lua(), L, index, lua::TypeLocomotion));
			auto* locomotion = slot ? *slot : nullptr;
			if (!locomotion || !platform::DerivesFrom(locomotion, "ILocomotion"))
				return nullptr;
			auto* bot = *reinterpret_cast<void**>(locomotion + ComponentBot);
			return bot ? const_cast<std::byte*>(static_cast<const std::byte*>(platform::CompleteObject(bot))) : nullptr;
		}

		int FramedCall(lua_State* L)
		{
			const auto& api = Lua();
			const auto& spec = *static_cast<const FramedFunction*>(api.touserdata(L, Data));
			auto entities = TrackedEntities();
			auto* active = EntityFrame::Active();
			if (active && active->Suspended())
				active = nullptr;
			int arguments = std::min(api.gettop(L), MaxArguments);
			if (!entities)
				return CallOriginal(L);

			if (spec.classes)
			{
				auto* self = EntityArgument(L, 1);
				bool matches = false;
				for (auto* name = spec.classes; self && *name && !matches; ++name)
					matches = platform::DerivesFrom(self, *name);
				if (!matches)
					return CallOriginal(L);
			}

			std::optional<math::Vector3d> origin;
			bool needed = false;
			std::vector<std::byte*> involved;
			auto consider = [&](std::byte* entity) {
				if (!entity || !entities->Origins().Tracks(entities->AbsOrigin(entity)))
					return;
				auto position = entities->Origin(entity);
				if (!origin)
					origin = position;
				needed = needed || Lossy(position) || (active && active->Placed(entity));
				involved.push_back(entity);
			};
			if (spec.locomotion)
			{
				// only with its bot placed
				auto* bot = LocomotionBot(L, 1);
				if (!bot)
					return CallOriginal(L);
				consider(bot);
			}
			else if (spec.atSelf)
				consider(EntityArgument(L, 1));
			for (int i = 1; i <= arguments; ++i)
			{
				if (Has(spec.entities, i))
					consider(EntityArgument(L, i));
				if (Has(spec.tables, i) && api.type(L, i) == lua::Table)
				{
					api.getfield(L, i, "Src");
					if (auto src = VectorArgument(L, -1))
						needed = needed || Lossy(*src);
					api.settop(L, -2);
				}
				if (Has(spec.points, i))
				{
					if (auto point = VectorArgument(L, i))
					{
						if (!origin)
							origin = *point;
						needed = needed || Lossy(*point);
					}
				}
			}
			if (!needed || (!origin && !active))
				return CallOriginal(L);

			int results = 0;
			bool ok = false;
			{
				std::optional<EntityFrame> own;
				EntityFrame* frame = active;
				if (!frame)
				{
					frame = &own.emplace(*entities, *origin);
					frame->SetDamageAtOrigin(true, spec.reportsOrigin);
				}
				for (auto* entity : involved)
				{
					// what stock works out from an entity left where it is is already in world space
					if (!frame->Place(entity))
					{
						own.reset();
						return CallOriginal(L);
					}
				}
				for (int i = 1; i <= arguments; ++i)
				{
					if (!Has(spec.points, i))
						continue;
					if (auto point = VectorArgument(L, i))
						ReplaceVector(L, i, *point - frame->Origin());
				}
				// the caller's tables get their own values back afterwards
				std::vector<std::pair<lua::VectorRef, math::Vector3d>> moved;
				for (int i = 1; i <= arguments; ++i)
				{
					if (!Has(spec.tables, i) || api.type(L, i) != lua::Table)
						continue;
					for (const char* field : PointFields)
					{
						api.getfield(L, i, field);
						if (auto vector = lua::VectorRef::At(api, L, -1))
						{
							auto value = vector->Get();
							vector->Set(value - frame->Origin());
							moved.emplace_back(*vector, value);
						}
						api.settop(L, -2);
					}
				}

				// Lua's calls stepped out of any frame on the way in
				engine::QueryFrame queries(frame->Origin());
				ok = CallOriginalInFrame(L, results);
				for (const auto& [vector, value] : moved)
					vector.Set(value);
				if (ok)
				{
					for (int i = 1; i <= results; ++i)
						ConvertResult(L, i, *frame, i < 32 && Has(spec.results, i), spec.fields);
				}
			}
			if (!ok)
				return api.error(L);
			return results;
		}
	}

	std::span<const FramedFunction> FramedFunctions()
	{
		return Functions;
	}

	std::expected<void, std::string> InstallFramedFunctions(const lua::Api& api, lua_State* L)
	{
		std::string missing;
		for (const auto& function : Functions)
		{
			auto wrapped = function.library ? WrapLibraryWith(api, L, function.library, function.name, &FramedCall, &function)
											: WrapWith(api, L, function.meta, function.name, &FramedCall, &function);
			if (!wrapped)
				missing += (missing.empty() ? "" : ", ") + wrapped.error();
		}
		if (!missing.empty())
			return std::unexpected(missing);
		return {};
	}
}
