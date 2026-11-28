#include "gmx/client/far_entities.h"

#include "gmx/client/bone_setup_patch.h"
#include "gmx/client/client_binary.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/lua/userdata.h"
#include "gmx/math/transform.h"
#include "gmx/mirror/mirror.h"
#include "gmx/server/lua_wrapping.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace gmx::client
{
	namespace
	{
		namespace wrapping = server::wrapping;
		using lua::lua_State;
		using math::Matrix3x4d;
		using math::Vector3d;

		/// Past this from the frame a float is coarser than stock's at the edge of its map
		constexpr double FarFromFrame = 16384.0;

		/// How many float steps of its inputs stock's result may be from GMX's
		constexpr double FloatSteps = 4.0;

		// SOLID_NONE, SOLID_BBOX, FSOLID_FORCE_WORLD_ALIGNED
		constexpr int SolidNone = 0;
		constexpr int SolidBox = 2;
		constexpr int ForceWorldAligned = 0x40;

		enum class Function
		{
			LocalToWorld,
			WorldToLocal,
			WorldTransform,
			WorldSpaceCenter,
			WorldSpaceAABB,
			NearestPoint,
			EyePos,
		};

		struct Wrapped
		{
			const char* name;
			Function function;
		};

		constexpr Wrapped Functions[] = {
			{"LocalToWorld", Function::LocalToWorld},
			{"WorldToLocal", Function::WorldToLocal},
			{"GetWorldTransformMatrix", Function::WorldTransform},
			{"WorldSpaceCenter", Function::WorldSpaceCenter},
			{"WorldSpaceAABB", Function::WorldSpaceAABB},
			{"NearestPoint", Function::NearestPoint},
			{"EyePos", Function::EyePos},
		};

		struct State
		{
			std::optional<ClientBinary> binary;
			ModuleImage image;
			void* entityList = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		using GetEntityFromHandleFn = void* (*)(void* list, const std::uint32_t* handle);

		/// The C_BaseEntity behind a handle. The entity list is there once client.dll has started
		std::byte* EntityOf(std::uint32_t handle)
		{
			auto& state = Current();
			if (!state.binary)
				return nullptr;
			if (!state.entityList)
			{
				auto list = EntityList(state.image);
				if (!list)
					return nullptr;
				state.entityList = *list;
			}
			auto getEntity = (*reinterpret_cast<GetEntityFromHandleFn**>(state.entityList))[GetClientEntityFromHandleSlot];
			return static_cast<std::byte*>(getEntity(state.entityList, &handle));
		}

		/// self:method() for self at 1, as Lua has it
		std::optional<Vector3d> VectorMethod(lua_State* L, const char* method)
		{
			const auto& api = wrapping::Lua();
			int top = api.gettop(L);
			std::optional<Vector3d> vector;
			if (wrapping::CallMethod(L, method, 1))
				vector = wrapping::VectorArgument(L, -1);
			api.settop(L, top);
			return vector;
		}

		std::optional<math::Angle> AngleMethod(lua_State* L, const char* method)
		{
			const auto& api = wrapping::Lua();
			int top = api.gettop(L);
			std::optional<math::Angle> angle;
			if (wrapping::CallMethod(L, method, 1))
				angle = lua::AngleAt(api, L, -1);
			api.settop(L, top);
			return angle;
		}

		double Largest(const Vector3d& v)
		{
			return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)});
		}

		/// Whether stock's float result can be GMX's double: within a few float steps of the largest of its inputs,
		/// which it was worked out from
		bool Agrees(const math::Vector3f& floats, const Vector3d& ours, double inputs)
		{
			Vector3d stock(floats);
			for (std::size_t i = 0; i < 3; ++i)
			{
				auto magnitude = static_cast<float>(std::max({std::abs(stock[i]), std::abs(ours[i]), inputs}));
				double step = std::nextafter(magnitude, INFINITY) - magnitude;
				if (!std::isfinite(stock[i]) || std::abs(stock[i] - ours[i]) > FloatSteps * step)
					return false;
			}
			return true;
		}

		/// The entity at 1's transform in double, when its floats can't give it: it's far from the frame, or its origin
		/// isn't a float there
		std::optional<Matrix3x4d> ExactTransform(lua_State* L, const Vector3d& frame)
		{
			auto origin = VectorMethod(L, "GetPos");
			auto angles = AngleMethod(L, "GetAngles");
			if (!origin || !angles)
				return std::nullopt;
			auto relative = *origin - frame;
			if (Largest(relative) <= FarFromFrame && Vector3d(mirror::Narrow(relative)) == relative)
				return std::nullopt;
			return math::AngleMatrix(*angles, *origin);
		}

		/// CCollisionProperty's collision space: the entity's transform, or world axes at its origin. Null for world axes
		std::optional<Matrix3x4d> CollisionRotation(lua_State* L, const Matrix3x4d& toWorld)
		{
			const auto& api = wrapping::Lua();
			int top = api.gettop(L);
			bool ok = wrapping::CallMethod(L, "GetSolid", 1) && wrapping::CallMethod(L, "GetSolidFlags", 1);
			int solid = ok ? static_cast<int>(api.tonumber(L, -2)) : SolidNone;
			int flags = ok ? static_cast<int>(api.tonumber(L, -1)) : 0;
			api.settop(L, top);
			if (solid == SolidNone || solid == SolidBox || (flags & ForceWorldAligned))
				return std::nullopt;
			return toWorld;
		}

		Vector3d CollisionToWorld(const std::optional<Matrix3x4d>& rotated, const Vector3d& origin, const Vector3d& local)
		{
			return rotated ? math::VectorTransform(local, *rotated) : local + origin;
		}

		Vector3d CollisionToLocal(const std::optional<Matrix3x4d>& rotated, const Vector3d& origin, const Vector3d& world)
		{
			return rotated ? math::VectorITransform(world, *rotated) : world - origin;
		}

		/// TransformAABB
		std::pair<Vector3d, Vector3d> TransformAABB(const Matrix3x4d& m, const Vector3d& mins, const Vector3d& maxs)
		{
			auto center = (mins + maxs) * 0.5;
			auto extents = maxs - center;
			auto worldCenter = math::VectorTransform(center, m);
			Vector3d worldExtents;
			for (int row = 0; row < 3; ++row)
			{
				worldExtents[static_cast<std::size_t>(row)] = std::abs(extents.x * m.m[row][0]) + std::abs(extents.y * m.m[row][1]) +
					std::abs(extents.z * m.m[row][2]);
			}
			return {worldCenter - worldExtents, worldCenter + worldExtents};
		}

		/// What GMX works out, before the stock call: up to two vectors, or a matrix
		struct Exact
		{
			std::optional<Vector3d> first;
			std::optional<Vector3d> second;
			std::optional<Matrix3x4d> matrix;
		};

		Exact Compute(lua_State* L, Function function, std::uint32_t handle, const Matrix3x4d& toWorld,
			const std::optional<Vector3d>& argument)
		{
			auto origin = toWorld.Origin();
			switch (function)
			{
			case Function::LocalToWorld:
				return {.first = argument ? std::optional(math::VectorTransform(*argument, toWorld)) : std::nullopt};
			case Function::WorldToLocal:
				return {.first = argument ? std::optional(math::VectorITransform(*argument, toWorld)) : std::nullopt};
			case Function::WorldTransform:
				return {.matrix = toWorld};
			case Function::WorldSpaceCenter:
			{
				auto center = VectorMethod(L, "OBBCenter");
				if (!center)
					return {};
				return {.first = CollisionToWorld(CollisionRotation(L, toWorld), origin, *center)};
			}
			case Function::WorldSpaceAABB:
			{
				auto mins = VectorMethod(L, "OBBMins");
				auto maxs = VectorMethod(L, "OBBMaxs");
				if (!mins || !maxs)
					return {};
				if (auto rotated = CollisionRotation(L, toWorld))
				{
					auto [low, high] = TransformAABB(*rotated, *mins, *maxs);
					return {.first = low, .second = high};
				}
				return {.first = *mins + origin, .second = *maxs + origin};
			}
			case Function::NearestPoint:
			{
				// CCollisionProperty::CalcNearestPoint: the closest point of the collision box
				auto mins = VectorMethod(L, "OBBMins");
				auto maxs = VectorMethod(L, "OBBMaxs");
				if (!argument || !mins || !maxs)
					return {};
				auto rotated = CollisionRotation(L, toWorld);
				auto local = CollisionToLocal(rotated, origin, *argument);
				for (std::size_t i = 0; i < 3; ++i)
					local[i] = std::clamp(local[i], (*mins)[i], (*maxs)[i]);
				return {.first = CollisionToWorld(rotated, origin, local)};
			}
			case Function::EyePos:
			{
				// C_BaseEntity::EyePosition: GetAbsOrigin() + m_vecViewOffset. A player in a vehicle or the local
				// player's chase view give something else, and stock's float stays
				auto* entity = EntityOf(handle);
				if (!entity)
					return {};
				math::Vector3f offset;
				std::memcpy(&offset, entity + Current().binary->viewOffset, sizeof(offset));
				return {.first = origin + Vector3d(offset)};
			}
			}
			return {};
		}

		/// Takes GMX's double for a vector result when stock's float agrees with it, else stock's from the frame
		void Settle(lua_State* L, int index, const std::optional<Vector3d>& exact, const Vector3d& from, bool world, double inputs)
		{
			auto vector = lua::VectorRef::At(wrapping::Lua(), L, index);
			if (!vector)
				return;
			auto stock = vector->Get();
			auto base = world ? from : Vector3d{};
			if (exact && Agrees(vector->Floats(), *exact - base, inputs))
				vector->Set(*exact);
			else if (world)
				vector->Set(stock + from);
		}

		int Wrapper(lua_State* L)
		{
			const auto& api = wrapping::Lua();
			auto function = *static_cast<const Function*>(api.touserdata(L, wrapping::Data));
			auto handle = lua::EntityHandleAt(api, L, 1);
			auto frame = FrameOfEntity(handle);
			if (!handle || !frame)
				return wrapping::CallOriginal(L);

			bool worldArgument = function == Function::WorldToLocal || function == Function::NearestPoint;
			std::optional<Vector3d> argument;
			if (worldArgument || function == Function::LocalToWorld)
				argument = wrapping::VectorArgument(L, 2);
			Exact exact;
			double inputs = 0.0;
			if (auto toWorld = ExactTransform(L, *frame))
			{
				exact = Compute(L, function, *handle, *toWorld, argument);
				inputs = Largest(toWorld->Origin() - *frame);
				if (worldArgument && argument)
					inputs = std::max(inputs, Largest(*argument - *frame));
			}
			if (worldArgument && argument)
				wrapping::ReplaceVector(L, 2, *argument - *frame);

			int results = wrapping::CallOriginal(L);
			switch (function)
			{
			case Function::WorldToLocal:
				if (results >= 1)
					Settle(L, 1, exact.first, *frame, false, inputs);
				break;
			case Function::WorldTransform:
				if (auto matrix = results >= 1 ? lua::MatrixRef::At(api, L, 1) : std::nullopt)
				{
					auto stock = matrix->Get();
					if (exact.matrix && Agrees(mirror::Narrow(stock.Translation()), exact.matrix->Origin() - *frame, inputs))
						matrix->Set(math::Matrix4x4d::From3x4(*exact.matrix));
					else
						matrix->SetTranslation(stock.Translation() + *frame);
				}
				break;
			case Function::WorldSpaceAABB:
				if (results >= 2)
				{
					Settle(L, 1, exact.first, *frame, true, inputs);
					Settle(L, 2, exact.second, *frame, true, inputs);
				}
				break;
			default:
				if (results >= 1)
					Settle(L, 1, exact.first, *frame, true, inputs);
				break;
			}
			return results;
		}
	}

	math::Vector3d ExactOrigin(std::uint32_t handle, const math::Vector3f& floats, const math::Vector3d& frame)
	{
		auto received = engine::LastReceivedOrigin(static_cast<int>(handle & 0x3FFF));
		if (received && received->world && mirror::SameBits(mirror::Narrow(received->value - frame), floats))
			return received->value;
		return frame + Vector3d(floats);
	}

	std::optional<math::Vector3d> FrameOfEntity(std::optional<std::uint32_t> handle)
	{
		if (handle && Placing())
		{
			if (auto origin = PlacedOrigin(*handle))
				return origin;
		}
		return engine::ClientFrame();
	}

	void SetFarEntitiesBinary(const ClientBinary& binary, const ModuleImage& image)
	{
		auto& state = Current();
		state.binary = binary;
		state.image = image;
	}

	std::expected<void, std::string> InstallFarEntityFunctions(const lua::Api& api, lua_State* L)
	{
		std::string missing;
		for (const auto& wrapped : Functions)
		{
			if (auto done = wrapping::WrapWith(api, L, "Entity", wrapped.name, &Wrapper, &wrapped.function); !done)
				missing += (missing.empty() ? "" : ", ") + done.error();
		}
		if (!missing.empty())
			return std::unexpected(missing);
		return {};
	}
}
