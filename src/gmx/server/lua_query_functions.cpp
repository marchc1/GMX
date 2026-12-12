#include "gmx/server/lua_query_functions.h"

#include "gmx/engine/double_queries.h"
#include "gmx/level/level_trace.h"
#include "gmx/lua/userdata.h"
#include "gmx/math/transform.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/entities.h"
#include "gmx/server/lua_wrapping.h"
#include "gmx/vphysics/constraint_frames.h"

#include <algorithm>
#include <cmath>
#include <array>

namespace gmx::server
{
	namespace
	{
		using lua::lua_State;
		using namespace wrapping;

		// where a float position loses whole units
		constexpr double FloatUnits = 16777216.0;
		constexpr double FloatEpsilon = 1.1920928955078125e-07;

		/// Whether the stock answer can't be vanilla's: a position that isn't exactly a float, or one where floats
		/// lose whole units. Otherwise the stock call keeps it bit for bit
		bool AnyFar(std::initializer_list<math::Vector3d> points)
		{
			return std::ranges::any_of(points, [](const math::Vector3d& p) {
				bool beyond = std::abs(p.x) > FloatUnits || std::abs(p.y) > FloatUnits || std::abs(p.z) > FloatUnits;
				return beyond || math::Vector3d(mirror::Narrow(p)) != p;
			});
		}

		/// The stock call with copies of the arguments, so they're still below its results. Returns the result count
		int CallKeepingArguments(lua_State* L)
		{
			const auto& api = Lua();
			int arguments = api.gettop(L);
			api.pushvalue(L, Original);
			for (int i = 1; i <= arguments; ++i)
				api.pushvalue(L, i);
			api.call(L, arguments, lua::MultipleReturns);
			return api.gettop(L) - arguments;
		}

		/// Drops the arguments below a call's results
		int OnlyResults(lua_State* L, int results)
		{
			const auto& api = Lua();
			int arguments = api.gettop(L) - results;
			for (int i = 0; i < arguments; ++i)
				api.remove(L, 1);
			return results;
		}

		void SetVectorField(lua_State* L, int table, const char* field, const math::Vector3d& value)
		{
			const auto& api = Lua();
			int top = api.gettop(L);
			api.getfield(L, table, field);
			if (auto vector = lua::VectorRef::At(api, L, -1))
				vector->Set(value);
			api.settop(L, top);
		}

		/// HitPos is the start plus the fraction of the way, as the engine works it out, and Normal the way's direction
		/// through VectorNormalize (length + FLT_EPSILON)
		void FixTrace(lua_State* L, int table, const engine::QueryRay& ray)
		{
			const auto& api = Lua();
			int top = api.gettop(L);
			api.getfield(L, table, "Fraction");
			double fraction = api.type(L, -1) == lua::Number ? api.tonumber(L, -1) : 1.0;
			api.settop(L, top);

			auto way = ray.end - ray.start;
			SetVectorField(L, table, "StartPos", ray.start);
			SetVectorField(L, table, "HitPos", ray.start + way * fraction);
			SetVectorField(L, table, "Normal", way * (1.0 / (std::sqrt(math::Dot(way, way)) + FloatEpsilon)));
		}

		/// self:method() returning a Vector, for self at an absolute index
		std::optional<math::Vector3d> MethodVector(lua_State* L, int self, const char* method)
		{
			const auto& api = Lua();
			int top = api.gettop(L);
			std::optional<math::Vector3d> vector;
			if (CallMethodOn(L, self, method, 1))
				vector = VectorArgument(L, -1);
			api.settop(L, top);
			return vector;
		}

		int Trace(lua_State* L, std::optional<math::Vector3d> mins, std::optional<math::Vector3d> maxs)
		{
			auto start = VectorField(L, 1, "start");
			auto end = VectorField(L, 1, "endpos");
			if (!start || !end || !AnyFar({*start, *end}))
				return CallOriginal(L);

			engine::QueryRay ray{.start = *start, .end = *end, .mins = mins.value_or(math::Vector3d{}), .maxs = maxs.value_or(math::Vector3d{})};
			int results;
			{
				engine::DoubleQuery query(ray);
				results = CallKeepingArguments(L);
			}

			// the trace returned, or the output table it was given
			const auto& api = Lua();
			int first = api.gettop(L) - results + 1;
			if (results >= 1 && api.type(L, first) == lua::Table)
				FixTrace(L, first, ray);
			else
			{
				api.getfield(L, 1, "output");
				if (api.type(L, -1) == lua::Table)
					FixTrace(L, api.gettop(L), ray);
				api.settop(L, -2);
			}
			return OnlyResults(L, results);
		}

		int UtilTraceLine(lua_State* L)
		{
			return Trace(L, std::nullopt, std::nullopt);
		}

		int UtilTraceHull(lua_State* L)
		{
			return Trace(L, VectorField(L, 1, "mins"), VectorField(L, 1, "maxs"));
		}

		/// util.TraceEntity(trace, entity): the entity's own box
		int UtilTraceEntity(lua_State* L)
		{
			// stock's errors for anything else
			if (Lua().type(L, 1) != lua::Table || !lua::EntityHandleAt(Lua(), L, 2))
				return CallOriginal(L);
			return Trace(L, MethodVector(L, 2, "OBBMins"), MethodVector(L, 2, "OBBMaxs"));
		}

		int EntsFindInBox(lua_State* L)
		{
			auto mins = VectorArgument(L, 1);
			auto maxs = VectorArgument(L, 2);
			if (!mins || !maxs || !AnyFar({*mins, *maxs}))
				return CallOriginal(L);
			std::array points{*mins, *maxs};
			engine::DoubleQuery query(points);
			return CallOriginal(L);
		}

		int EntsFindAlongRay(lua_State* L)
		{
			auto start = VectorArgument(L, 1);
			auto end = VectorArgument(L, 2);
			if (!start || !end || !AnyFar({*start, *end}))
				return CallOriginal(L);
			engine::DoubleQuery query(engine::QueryRay{.start = *start, .end = *end,
				.mins = VectorArgument(L, 3).value_or(math::Vector3d{}), .maxs = VectorArgument(L, 4).value_or(math::Vector3d{})});
			return CallOriginal(L);
		}

		// SOLID_NONE, SOLID_BBOX, FSOLID_FORCE_WORLD_ALIGNED
		constexpr int SolidNone = 0;
		constexpr int SolidBox = 2;
		constexpr int ForceWorldAligned = 0x40;

		/// CCollisionProperty's collision space for the entity at an absolute index
		std::optional<math::Matrix3x4d> CollisionToWorld(lua_State* L, int index)
		{
			const auto& api = Lua();
			auto entities = TrackedEntities();
			auto handle = lua::EntityHandleAt(api, L, index);
			auto entity = (entities && handle) ? entities->FromHandle(*handle) : nullptr;
			if (!entity)
				return std::nullopt;

			int top = api.gettop(L);
			bool ok = CallMethodOn(L, index, "GetSolid", 1) && CallMethodOn(L, index, "GetSolidFlags", 1);
			int solid = ok ? static_cast<int>(api.tonumber(L, -2)) : SolidNone;
			int flags = ok ? static_cast<int>(api.tonumber(L, -1)) : 0;
			api.settop(L, top);
			if (!ok)
				return std::nullopt;
			if (solid == SolidNone || solid == SolidBox || (flags & ForceWorldAligned))
				return math::AngleMatrix(math::Angle{}, entities->Origin(entity));
			return entities->ToWorld(entity);
		}

		/// IsBoxIntersectingSphere on the entity's collision box, in its collision space
		bool InSphere(lua_State* L, int index, const math::Vector3d& center, double radius)
		{
			auto frame = CollisionToWorld(L, index);
			auto mins = frame ? MethodVector(L, index, "OBBMins") : std::nullopt;
			auto maxs = frame ? MethodVector(L, index, "OBBMaxs") : std::nullopt;
			if (!mins || !maxs)
				return false;

			auto local = math::VectorITransform(center, *frame);
			double distanceSqr = 0.0;
			for (std::size_t i = 0; i < 3; ++i)
			{
				double outside = std::max({(*mins)[i] - local[i], 0.0, local[i] - (*maxs)[i]});
				distanceSqr += outside * outside;
			}
			return distanceSqr <= radius * radius;
		}

		/// FindEntityInSphere tests in float: far out, ask for more, then keep what the test passes in double
		int EntsFindInSphere(lua_State* L)
		{
			const auto& api = Lua();
			auto center = VectorArgument(L, 1);
			if (!center || !AnyFar({*center}) || api.type(L, 2) != lua::Number)
				return CallOriginal(L);

			double radius = api.tonumber(L, 2);
			api.pushnumber(L, radius + vphysics::FloatSlack(math::Length(*center)));
			api.insert(L, 2);
			api.remove(L, 3);
			int results = CallOriginal(L);
			if (results < 1 || api.type(L, 1) != lua::Table)
				return results;

			int found = 1;
			api.createtable(L, 0, 0);
			int kept = api.gettop(L);
			int count = 0;
			for (int i = 1;; ++i)
			{
				api.pushnumber(L, i);
				api.rawget(L, found);
				if (api.type(L, -1) == lua::Nil)
				{
					api.settop(L, kept);
					break;
				}
				int entity = api.gettop(L);
				if (InSphere(L, entity, *center, radius))
				{
					api.pushvalue(L, entity);
					api.rawseti(L, kept, ++count);
				}
				api.settop(L, kept);
			}
			api.insert(L, 1);
			api.settop(L, 1);
			return 1;
		}
	}

	namespace
	{
		/// FindInCone(origin, normal, range, cosine): the entities in the box origin +- range whose centre lies within
		/// the cone. Far out the box is given in double, and the cone is tested here in double instead of in float
		int EntsFindInCone(lua_State* L)
		{
			const auto& api = Lua();
			auto origin = VectorArgument(L, 1);
			auto normal = VectorArgument(L, 2);
			if (!origin || !normal || !AnyFar({*origin}) || api.type(L, 3) != lua::Number || api.type(L, 4) != lua::Number)
				return CallOriginal(L);

			// the stock box is a unit wider than the range
			double range = api.tonumber(L, 3);
			double cosine = api.tonumber(L, 4);
			auto floatOrigin = mirror::Narrow(*origin);
			auto floatRange = static_cast<float>(range) + 1.0f;
			math::Vector3f lo{floatOrigin.x - floatRange, floatOrigin.y - floatRange, floatOrigin.z - floatRange};
			math::Vector3f hi{floatOrigin.x + floatRange, floatOrigin.y + floatRange, floatOrigin.z + floatRange};
			math::Vector3d reach{range + 1.0, range + 1.0, range + 1.0};
			std::array box{std::pair{lo, *origin - reach}, std::pair{hi, *origin + reach}};

			api.pushnumber(L, -2.0);
			api.insert(L, 4);
			api.remove(L, 5);
			int results;
			{
				engine::DoubleQuery query(box);
				results = CallOriginal(L);
			}
			if (results < 1 || api.type(L, 1) != lua::Table)
				return results;

			int found = 1;
			api.createtable(L, 0, 0);
			int kept = api.gettop(L);
			int count = 0;
			for (int i = 1;; ++i)
			{
				api.pushnumber(L, i);
				api.rawget(L, found);
				if (api.type(L, -1) == lua::Nil)
				{
					api.settop(L, kept);
					break;
				}
				int entity = api.gettop(L);
				if (auto center = MethodVector(L, entity, "WorldSpaceCenter"))
				{
					auto toward = *center - *origin;
					double length = math::Length(toward);
					double along = length > 0.0 ? math::Dot(toward, *normal) / length : 0.0;
					if (along > cosine)
					{
						api.pushvalue(L, entity);
						api.rawseti(L, kept, ++count);
					}
				}
				api.settop(L, kept);
			}
			api.insert(L, 1);
			api.settop(L, 1);
			return 1;
		}
	}

	namespace
	{
		/// The engine's answer is a cluster that isn't -1, and on a GMX map that's everywhere. Stock says no inside solid
		int UtilIsInWorld(lua_State* L)
		{
			const auto& api = Lua();
			auto point = VectorArgument(L, 1);
			auto level = level::CurrentLevel();
			if (!point || !level)
				return CallOriginal(L);
			auto ground = level->GroundHeight(point->x, point->y);
			if ((ground && point->z < *ground) || (level::PointContents(*level, *point) & gmxmap::ContentsSolid))
			{
				api.pushboolean(L, false);
				return 1;
			}
			return CallOriginal(L);
		}
	}

	std::expected<void, std::string> InstallWorldChecks(const lua::Api& api, lua_State* L)
	{
		return WrapLibrary(api, L, "util", "IsInWorld", UtilIsInWorld);
	}

	std::expected<void, std::string> InstallQueryFunctions(const lua::Api& api, lua_State* L)
	{
		struct Wrapper
		{
			const char* library;
			const char* field;
			lua::CFunction function;
		};
		constexpr Wrapper Wrappers[] = {
			{"util", "TraceLine", UtilTraceLine},
			{"util", "TraceHull", UtilTraceHull},
			{"util", "TraceEntity", UtilTraceEntity},
			{"ents", "FindInBox", EntsFindInBox},
			{"ents", "FindAlongRay", EntsFindAlongRay},
			{"ents", "FindInSphere", EntsFindInSphere},
			{"ents", "FindInCone", EntsFindInCone},
		};
		for (const auto& [library, field, function] : Wrappers)
		{
			if (auto wrapped = WrapLibrary(api, L, library, field, function); !wrapped)
				return wrapped;
		}
		return {};
	}
}
