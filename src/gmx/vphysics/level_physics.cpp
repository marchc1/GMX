#include "gmx/vphysics/level_physics.h"

#include "gmx/engine/double_queries.h"
#include "gmx/level/level.h"
#include "gmx/log.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/static_objects.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <array>
#include <chrono>
#include <map>
#include <memory>
#include <tuple>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		// IPhysicsCollision
		/// ConvexFromVerts(Vector** points, int count)
		constexpr int ConvexFromVertsSlot = 1;
		constexpr int PolysoupCreateSlot = 10;
		constexpr int PolysoupDestroySlot = 11;
		constexpr int PolysoupAddTriangleSlot = 12;
		constexpr int ConvertPolysoupToCollideSlot = 13;
		constexpr int ConvertConvexToCollideSlot = 14;
		// IPhysicsEnvironment
		constexpr int IsCollisionModelUsedSlot = 55;
		/// vphysics drops a triangle smaller than 7.75e-4 square inches with a warning
		constexpr double SmallestTriangle = 1e-3;

		using GetCallbackFlagsFn = unsigned short (*)(void* object);
		using SetCallbackFlagsFn = void (*)(void* object, unsigned short flags);
		using SetContentsFn = void (*)(void* object, unsigned int contents);
		using IsCollisionModelUsedFn = bool (*)(void* environment, void* collide);

		struct Body
		{
			void* object = nullptr;
			void* collide = nullptr;
		};

		struct State
		{
			void* environment = nullptr;
			void* worldEntity = nullptr;
			std::shared_ptr<const level::Level> level;
			std::vector<Body> bodies;
			/// Destroyed with their level, kept until the environment's dead objects no longer use them
			std::vector<void*> retired;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		int SurfaceOf(const level::Level& level, std::uint32_t material)
		{
			return material < level.surfaceIndices.size() ? level.surfaceIndices[material] : 0;
		}

		void* HullsCollide(void* collision, const level::Level& level, const std::vector<std::uint32_t>& hulls)
		{
			std::vector<void*> convexes;
			std::vector<Vector3f> points;
			std::vector<Vector3f*> pointers;
			for (auto index : hulls)
			{
				const auto& hull = level.hulls[index];
				points.clear();
				for (std::uint32_t v = 0; v < hull.vertexCount; ++v)
				{
					const auto& p = level.hullData.vertices[hull.vertexFirst + v].position;
					points.push_back({p[0], p[1], p[2]});
				}
				pointers.clear();
				for (auto& point : points)
					pointers.push_back(&point);
				if (pointers.size() < 4)
					continue;
				auto* convex = Virtual<void* (*)(void*, Vector3f**, int)>(collision, ConvexFromVertsSlot)(collision, pointers.data(),
					static_cast<int>(pointers.size()));
				if (convex)
					convexes.push_back(convex);
			}
			if (convexes.empty())
				return nullptr;
			// it frees the convexes
			return Virtual<void* (*)(void*, void**, int)>(collision, ConvertConvexToCollideSlot)(collision, convexes.data(),
				static_cast<int>(convexes.size()));
		}

		void* ColumnCollide(void* collision, const level::Level& level, const level::Column& column, const math::Vector3d& corner)
		{
			auto* soup = Virtual<void* (*)(void*)>(collision, PolysoupCreateSlot)(collision);
			if (!soup)
				return nullptr;
			auto last = level.world.samplesPerColumn - 1;
			int triangles = 0;
			auto local = [&](std::uint32_t i, std::uint32_t j) {
				auto p = level.SamplePoint(column, i, j) - corner;
				return Vector3f{static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
			};
			for (std::uint32_t j = 0; j < last; ++j)
			{
				for (std::uint32_t i = 0; i < last; ++i)
				{
					if (level.IsHole(column, i, j))
						continue;
					auto p00 = local(i, j), p10 = local(i + 1, j), p11 = local(i + 1, j + 1), p01 = local(i, j + 1);
					// clockwise from above, as vphysics wants its triangles' fronts
					for (const auto& triangle : {std::array{p00, p11, p10}, std::array{p00, p01, p11}})
					{
						Virtual<void (*)(void*, void*, const Vector3f&, const Vector3f&, const Vector3f&, int)>(collision,
							PolysoupAddTriangleSlot)(collision, soup, triangle[0], triangle[1], triangle[2], 0);
						++triangles;
					}
				}
			}
			void* collide = nullptr;
			if (triangles)
				collide = Virtual<void* (*)(void*, void*, bool)>(collision, ConvertPolysoupToCollideSlot)(collision, soup, false);
			Virtual<void (*)(void*, void*)>(collision, PolysoupDestroySlot)(collision, soup);
			return collide;
		}

		void* MakeObject(State& state, void* collide, int surface, unsigned contents, const math::Vector3d& corner, const char* name)
		{
			auto* environment = state.environment;
			// a client's physics is in its frame, and moves with it
			auto origin = corner - engine::ClientFrame().value_or(math::Vector3d{});
			Vector3f position{static_cast<float>(origin.x), static_cast<float>(origin.y), static_cast<float>(origin.z)};
			Vector3f angles{0.0f, 0.0f, 0.0f};
			ObjectParams params;
			params.name = name;
			params.gameData = state.worldEntity;
			auto* object = Virtual<CreatePolyObjectFn>(environment, CreatePolyObjectStaticSlot)(environment, collide, surface, &position,
				&angles, &params);
			if (!object)
				return nullptr;
			auto flags = Virtual<GetCallbackFlagsFn>(object, GetCallbackFlagsSlot)(object);
			Virtual<SetCallbackFlagsFn>(object, SetCallbackFlagsSlot)(object, static_cast<unsigned short>(flags | FluidTouchCallback));
			Virtual<SetContentsFn>(object, SetContentsSlot)(object, contents);
			// made through float metres: far out it goes where the double says
			if (DoublePhysicsObjects() && IsFar(origin))
				DoublePhysicsObjects()->SetPosition(static_cast<GamePhysicsObject*>(object), origin, {}, true);
			state.bodies.push_back({object, collide});
			return object;
		}

		void Make(State& state, const level::Level& level)
		{
			auto* collision = PhysicsInterfaces().collision;
			auto start = std::chrono::steady_clock::now();
			int hullCount = 0;
			for (const auto& tile : level.tiles)
			{
				// one object per contents and surface
				std::map<std::tuple<std::uint32_t, int>, std::vector<std::uint32_t>> groups;
				for (std::uint32_t p = 0; p < tile.pieceCount; ++p)
				{
					auto index = level.pieces[tile.pieceFirst + p].hull;
					const auto& hull = level.hulls[index];
					groups[{hull.contents, SurfaceOf(level, hull.material)}].push_back(index);
				}
				auto corner = level.Corner(tile);
				for (const auto& [key, hulls] : groups)
				{
					auto [contents, surface] = key;
					auto* collide = HullsCollide(collision, level, hulls);
					if (!collide)
						continue;
					if (!MakeObject(state, collide, surface, contents, corner, "gmx world"))
						Virtual<void (*)(void*, void*)>(collision, DestroyCollideSlot)(collision, collide);
					hullCount += static_cast<int>(hulls.size());
				}
			}
			int columns = 0;
			for (const auto& column : level.columns)
			{
				math::Vector3d corner{column.record.index[0] * level.world.tileSize, column.record.index[1] * level.world.tileSize, 0.0};
				auto* collide = ColumnCollide(collision, level, column, corner);
				if (!collide)
					continue;
				if (MakeObject(state, collide, SurfaceOf(level, column.record.material), gmxmap::ContentsSolid, corner, "gmx ground"))
					++columns;
				else
					Virtual<void (*)(void*, void*)>(collision, DestroyCollideSlot)(collision, collide);
			}
			Log::Info("map {}: {} hulls and {} ground columns in {} static objects, in {:.0f} ms", level.name, hullCount, columns,
				state.bodies.size(), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
		}
	}

	void UpdateLevelPhysics()
	{
		auto& state = Current();
		const auto& interfaces = PhysicsInterfaces();
		if (!interfaces.physics)
			return;
		auto* environment = Virtual<GetEnvironmentFn>(interfaces.physics, GetActiveEnvironmentByIndexSlot)(interfaces.physics, 0);
		if (environment != state.environment)
		{
			// a gone environment took its objects with it
			state.bodies.clear();
			state.retired.clear();
			state.level.reset();
			state.worldEntity = nullptr;
			state.environment = environment;
		}
		if (!environment)
			return;
		auto* collision = interfaces.collision;
		// with the delete queue on (the server's), a destroyed object stays in the world until the queue is cleaned up
		std::erase_if(state.retired, [&](void* collide) {
			if (Virtual<IsCollisionModelUsedFn>(environment, IsCollisionModelUsedSlot)(environment, collide))
				return false;
			Virtual<void (*)(void*, void*)>(collision, DestroyCollideSlot)(collision, collide);
			return true;
		});

		auto level = level::CurrentLevel();
		if (level == state.level)
			return;
		for (auto& body : state.bodies)
		{
			Virtual<DestroyObjectFn>(environment, DestroyObjectSlot)(environment, body.object);
			state.retired.push_back(body.collide);
		}
		state.bodies.clear();
		state.level.reset();
		if (!level)
			return;
		if (!state.worldEntity)
		{
			int count = 0;
			auto* const* objects = Virtual<GetObjectListFn>(environment, GetObjectListSlot)(environment, &count);
			state.worldEntity = FindWorldEntity(objects, count);
			if (!state.worldEntity)
				return;
		}
		state.level = level;
		Make(state, *level);
	}
}
