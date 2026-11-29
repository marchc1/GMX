#include "gmx/server/ground_physics.h"

#include "gmx/log.h"
#include "gmx/platform/rtti.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/vphysics_patch.h"
#include "gmx/world/world.h"

#include <cmath>
#include <compare>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <windows.h>

namespace gmx::server
{
	namespace
	{
		constexpr double TileSize = 8192.0;
		/// How deep a tile's box goes under the ground
		constexpr double Depth = 1024.0;
		/// Objects get tiles under them from this high above the ground: 32 ticks at mach 10
		constexpr double Above = 65536.0;
		constexpr double Below = 8192.0;
		/// Server frames a tile stays after nothing needs it
		constexpr int KeepFrames = 132;

		// IPhysics (after IAppSystem's 5), IPhysicsEnvironment, IPhysicsCollision, IPhysicsSurfaceProps, IPhysicsObject
		constexpr int GetActiveEnvironmentByIndexSlot = 7;
		constexpr int CreatePolyObjectStaticSlot = 8;
		constexpr int DestroyObjectSlot = 10;
		constexpr int GetObjectListSlot = 47;
		constexpr int DestroyCollideSlot = 16;
		constexpr int BBoxToCollideSlot = 29;
		constexpr int GetSurfaceIndexSlot = 3;
		constexpr int IsStaticSlot = 1;
		constexpr int GetGameDataSlot = 17;

		struct Vector3f
		{
			float x, y, z;
		};

		/// objectparams_t
		struct ObjectParams
		{
			Vector3f* massCenterOverride = nullptr;
			float mass = 1.0f;
			float inertia = 1.0f;
			float damping = 0.0f;
			float rotDamping = 0.0f;
			float rotInertiaLimit = 0.0f;
			const char* name = "gmx ground";
			void* gameData = nullptr;
			float volume = 0.0f;
			float dragCoefficient = 1.0f;
			bool enableCollisions = true;
		};

		using CreateInterfaceFn = void* (*)(const char* name, int* code);
		using GetEnvironmentFn = void* (*)(void* physics, int index);
		using CreatePolyObjectFn = void* (*)(void* environment, const void* collide, int material, const Vector3f* position,
			const Vector3f* angles, ObjectParams* params);
		using DestroyObjectFn = void (*)(void* environment, void* object);
		using GetObjectListFn = void* const* (*)(const void* environment, int* count);
		using DestroyCollideFn = void (*)(void* collision, void* collide);
		using BBoxToCollideFn = void* (*)(void* collision, const Vector3f* mins, const Vector3f* maxs);
		using GetSurfaceIndexFn = int (*)(const void* props, const char* name);
		using IsStaticFn = bool (*)(const void* object);
		using GetGameDataFn = void* (*)(const void* object);

		struct TileKey
		{
			std::int64_t x;
			std::int64_t y;

			auto operator<=>(const TileKey&) const = default;
		};

		struct Tile
		{
			void* object = nullptr;
			int lastNeeded = 0;
		};

		struct State
		{
			void* physics = nullptr;
			void* collision = nullptr;
			void* surfaceProps = nullptr;
			void* environment = nullptr;
			std::shared_ptr<const world::World> world;
			void* collide = nullptr;
			void* worldEntity = nullptr;
			int material = 0;
			int frame = 0;
			std::map<TileKey, Tile> tiles;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		template <class Fn>
		Fn Virtual(const void* object, int slot)
		{
			return reinterpret_cast<Fn>((*static_cast<void* const* const*>(object))[slot]);
		}

		bool Connect(State& state)
		{
			if (state.physics)
				return true;
			auto module = GetModuleHandleW(L"vphysics.dll");
			auto create = module ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(module, "CreateInterface")) : nullptr;
			if (!create)
				return false;
			state.physics = create("VPhysics031", nullptr);
			state.collision = create("VPhysicsCollision007", nullptr);
			state.surfaceProps = create("VPhysicsSurfaceProps001", nullptr);
			if (!state.physics || !state.collision || !state.surfaceProps)
			{
				Log::Warning("ground physics: vphysics' interfaces aren't there");
				state.physics = nullptr;
				return false;
			}
			return true;
		}

		/// Drops what belongs to the last world. Its objects only need destroying if their environment is still there
		void Forget(State& state, bool environmentAlive)
		{
			if (environmentAlive)
			{
				for (auto& [key, tile] : state.tiles)
					Virtual<DestroyObjectFn>(state.environment, DestroyObjectSlot)(state.environment, tile.object);
			}
			state.tiles.clear();
			if (state.collide)
				Virtual<DestroyCollideFn>(state.collision, DestroyCollideSlot)(state.collision, state.collide);
			state.collide = nullptr;
			state.worldEntity = nullptr;
		}

		/// The world entity, from the map's own static objects
		void* FindWorldEntity(void* const* objects, int count)
		{
			for (int i = 0; i < count; ++i)
			{
				if (!Virtual<IsStaticFn>(objects[i], IsStaticSlot)(objects[i]))
					continue;
				auto* data = Virtual<GetGameDataFn>(objects[i], GetGameDataSlot)(objects[i]);
				if (data && platform::ClassNameOf(data) == "CWorld")
					return data;
			}
			return nullptr;
		}

		math::Vector3d PositionOf(void* object)
		{
			auto* doubles = vphysics::DoublePhysicsObjects();
			return doubles->GetPosition(static_cast<vphysics::GamePhysicsObject*>(object)).position;
		}

		bool InsideIsland(const world::World& world, const TileKey& key)
		{
			const auto& island = world.interior;
			double x0 = static_cast<double>(key.x) * TileSize;
			double y0 = static_cast<double>(key.y) * TileSize;
			return x0 >= island.min.x && x0 + TileSize <= island.max.x && y0 >= island.min.y && y0 + TileSize <= island.max.y;
		}

		void* MakeTile(State& state, const TileKey& key, double height)
		{
			math::Vector3d centre{(static_cast<double>(key.x) + 0.5) * TileSize, (static_cast<double>(key.y) + 0.5) * TileSize, height};
			Vector3f position{static_cast<float>(centre.x), static_cast<float>(centre.y), static_cast<float>(centre.z)};
			Vector3f angles{0.0f, 0.0f, 0.0f};
			ObjectParams params;
			params.gameData = state.worldEntity;
			auto* object = Virtual<CreatePolyObjectFn>(state.environment, CreatePolyObjectStaticSlot)(state.environment,
				state.collide, state.material, &position, &angles, &params);
			// made through float metres: far out it lands where the double says
			if (object && vphysics::IsFar(centre))
				vphysics::DoublePhysicsObjects()->SetPosition(static_cast<vphysics::GamePhysicsObject*>(object), centre, {}, true);
			return object;
		}
	}

	void UpdateGroundPhysics()
	{
		auto& state = Current();
		if (!vphysics::DoublePhysicsObjects() || !Connect(state))
			return;
		auto* environment = Virtual<GetEnvironmentFn>(state.physics, GetActiveEnvironmentByIndexSlot)(state.physics, 0);
		auto world = world::CurrentWorld();
		if (environment != state.environment || world != state.world)
		{
			Forget(state, environment == state.environment && environment);
			state.environment = environment;
			state.world = world;
		}
		if (!environment || !world || !world->ground)
			return;
		auto surface = world->ground->SurfaceIn({-1e300, -1e300, -1e300}, {1e300, 1e300, 1e300});
		if (!surface)
			return;

		int count = 0;
		auto* const* objects = Virtual<GetObjectListFn>(environment, GetObjectListSlot)(environment, &count);
		if (!state.worldEntity)
		{
			state.worldEntity = FindWorldEntity(objects, count);
			if (!state.worldEntity)
				return;
			Vector3f mins{static_cast<float>(-TileSize / 2), static_cast<float>(-TileSize / 2), static_cast<float>(-Depth)};
			Vector3f maxs{static_cast<float>(TileSize / 2), static_cast<float>(TileSize / 2), 0.0f};
			state.collide = Virtual<BBoxToCollideFn>(state.collision, BBoxToCollideSlot)(state.collision, &mins, &maxs);
			state.material = std::max(0, Virtual<GetSurfaceIndexFn>(state.surfaceProps, GetSurfaceIndexSlot)(state.surfaceProps,
				surface->surfaceProp.c_str()));
			Log::Info("ground physics: on, {} ground", surface->surfaceProp);
		}
		if (!state.collide)
			return;

		++state.frame;
		// the list is the environment's own: making tiles adds to it, so they're made after
		std::set<TileKey> needed;
		for (int i = 0; i < count; ++i)
		{
			if (Virtual<IsStaticFn>(objects[i], IsStaticSlot)(objects[i]))
				continue;
			auto position = PositionOf(objects[i]);
			if (position.z > surface->height + Above || position.z < surface->height - Below)
				continue;
			auto tx = static_cast<std::int64_t>(std::floor(position.x / TileSize));
			auto ty = static_cast<std::int64_t>(std::floor(position.y / TileSize));
			for (std::int64_t dx = -1; dx <= 1; ++dx)
			{
				for (std::int64_t dy = -1; dy <= 1; ++dy)
				{
					TileKey key{tx + dx, ty + dy};
					if (!InsideIsland(*world, key))
						needed.insert(key);
				}
			}
		}
		for (const auto& key : needed)
		{
			auto& tile = state.tiles[key];
			if (!tile.object)
				tile.object = MakeTile(state, key, surface->height);
			tile.lastNeeded = state.frame;
		}

		for (auto it = state.tiles.begin(); it != state.tiles.end();)
		{
			if (state.frame - it->second.lastNeeded <= KeepFrames && it->second.object)
			{
				++it;
				continue;
			}
			if (it->second.object)
				Virtual<DestroyObjectFn>(environment, DestroyObjectSlot)(environment, it->second.object);
			it = state.tiles.erase(it);
		}
	}
}
