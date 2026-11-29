#include "gmx/server/ground_physics.h"

#include "gmx/log.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/mirror/mirror.h"
#include "gmx/vphysics/static_objects.h"
#include "gmx/world/boxes.h"
#include "gmx/vphysics/vphysics_patch.h"
#include "gmx/world/world.h"

#include <cmath>
#include <compare>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <vector>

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

		using DestroyCollideFn = void (*)(void* collision, void* collide);
		using BBoxToCollideFn = void* (*)(void* collision, const vphysics::Vector3f* mins, const vphysics::Vector3f* maxs);

		struct TileKey
		{
			std::int64_t x;
			std::int64_t y;

			auto operator<=>(const TileKey&) const = default;
		};

		struct Tile
		{
			bool made = false;
			std::vector<void*> objects;
			/// For pieces of a tile around holes. Whole tiles share the state's
			std::vector<void*> collides;
			int lastNeeded = 0;
		};

		struct State
		{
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

		void DestroyCollide(void* collide)
		{
			auto* collision = vphysics::PhysicsInterfaces().collision;
			vphysics::Virtual<DestroyCollideFn>(collision, vphysics::DestroyCollideSlot)(collision, collide);
		}

		/// Its objects only need destroying if their environment is still there
		void DestroyTile(void* environment, Tile& tile, bool environmentAlive)
		{
			if (environmentAlive)
			{
				for (auto* object : tile.objects)
					vphysics::Virtual<vphysics::DestroyObjectFn>(environment, vphysics::DestroyObjectSlot)(environment, object);
			}
			for (auto* collide : tile.collides)
				DestroyCollide(collide);
			tile.objects.clear();
			tile.collides.clear();
		}

		/// Drops what belongs to the last world
		void Forget(State& state, bool environmentAlive)
		{
			for (auto& [key, tile] : state.tiles)
				DestroyTile(state.environment, tile, environmentAlive);
			state.tiles.clear();
			if (state.collide)
				DestroyCollide(state.collide);
			state.collide = nullptr;
			state.worldEntity = nullptr;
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

		void* MakeObject(State& state, void* collide, const math::Vector3d& centre)
		{
			vphysics::Vector3f position{static_cast<float>(centre.x), static_cast<float>(centre.y), static_cast<float>(centre.z)};
			vphysics::Vector3f angles{0.0f, 0.0f, 0.0f};
			vphysics::ObjectParams params;
			params.name = "gmx ground";
			params.gameData = state.worldEntity;
			auto* object = vphysics::Virtual<vphysics::CreatePolyObjectFn>(state.environment, vphysics::CreatePolyObjectStaticSlot)(state.environment,
				collide, state.material, &position, &angles, &params);
			// made through float metres: far out it lands where the double says
			if (object && vphysics::IsFar(centre))
				vphysics::DoublePhysicsObjects()->SetPosition(static_cast<vphysics::GamePhysicsObject*>(object), centre, {}, true);
			return object;
		}

		/// The tile's box under the ground, less what other layers clear
		void MakeTile(State& state, const world::World& world, const TileKey& key, double height, Tile& tile)
		{
			tile.made = true;
			math::Vector3d centre{(static_cast<double>(key.x) + 0.5) * TileSize, (static_cast<double>(key.y) + 0.5) * TileSize, height};
			partition::Bounds box{{centre.x - TileSize / 2, centre.y - TileSize / 2, height - Depth},
				{centre.x + TileSize / 2, centre.y + TileSize / 2, height}};
			auto holes = world::GroundHoles(world, box);
			if (holes.empty())
			{
				if (auto* object = MakeObject(state, state.collide, centre))
					tile.objects.push_back(object);
				return;
			}
			auto* collision = vphysics::PhysicsInterfaces().collision;
			for (const auto& piece : world::SubtractAll({box}, holes))
			{
				auto middle = (piece.min + piece.max) * 0.5;
				auto mins = mirror::Narrow(piece.min - middle);
				auto maxs = mirror::Narrow(piece.max - middle);
				vphysics::Vector3f lo{mins.x, mins.y, mins.z};
				vphysics::Vector3f hi{maxs.x, maxs.y, maxs.z};
				auto* collide = vphysics::Virtual<BBoxToCollideFn>(collision, vphysics::BBoxToCollideSlot)(collision, &lo, &hi);
				if (!collide)
					continue;
				tile.collides.push_back(collide);
				if (auto* object = MakeObject(state, collide, middle))
					tile.objects.push_back(object);
			}
		}
	}

	void UpdateGroundPhysics()
	{
		auto& state = Current();
		const auto& interfaces = vphysics::PhysicsInterfaces();
		if (!vphysics::DoublePhysicsObjects() || !interfaces.physics)
			return;
		auto* environment = vphysics::Virtual<vphysics::GetEnvironmentFn>(interfaces.physics, vphysics::GetActiveEnvironmentByIndexSlot)(
			interfaces.physics, 0);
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
		auto* const* objects = vphysics::Virtual<vphysics::GetObjectListFn>(environment, vphysics::GetObjectListSlot)(environment, &count);
		if (!state.worldEntity)
		{
			state.worldEntity = vphysics::FindWorldEntity(objects, count);
			if (!state.worldEntity)
				return;
			vphysics::Vector3f mins{static_cast<float>(-TileSize / 2), static_cast<float>(-TileSize / 2), static_cast<float>(-Depth)};
			vphysics::Vector3f maxs{static_cast<float>(TileSize / 2), static_cast<float>(TileSize / 2), 0.0f};
			state.collide = vphysics::Virtual<BBoxToCollideFn>(interfaces.collision, vphysics::BBoxToCollideSlot)(interfaces.collision, &mins, &maxs);
			state.material = std::max(0, vphysics::Virtual<vphysics::GetSurfaceIndexFn>(interfaces.surfaceProps, vphysics::GetSurfaceIndexSlot)(
				interfaces.surfaceProps, surface->surfaceProp.c_str()));
			Log::Info("ground physics: on, {} ground", surface->surfaceProp);
		}
		if (!state.collide)
			return;

		++state.frame;
		// the list is the environment's own: making tiles adds to it, so they're made after
		std::set<TileKey> needed;
		for (int i = 0; i < count; ++i)
		{
			if (vphysics::Virtual<vphysics::IsStaticFn>(objects[i], vphysics::IsStaticSlot)(objects[i]))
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
			if (!tile.made)
				MakeTile(state, *world, key, surface->height, tile);
			tile.lastNeeded = state.frame;
		}

		for (auto it = state.tiles.begin(); it != state.tiles.end();)
		{
			if (state.frame - it->second.lastNeeded <= KeepFrames)
			{
				++it;
				continue;
			}
			DestroyTile(environment, it->second, true);
			it = state.tiles.erase(it);
		}
	}
}
