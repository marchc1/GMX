#include "gmx/vphysics/level_physics.h"

#include "gmx/client/game_files.h"
#include "gmx/engine/double_queries.h"
#include "gmx/level/level.h"
#include "gmx/level/level_light.h"
#include "gmx/log.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/static_objects.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <array>
#include <cstring>
#include <chrono>
#include <map>
#include <mutex>
#include <string_view>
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
		/// TraceBox(const Ray_t&, const CPhysCollide*, const Vector& origin, const QAngle& angles, trace_t*): the overload
		/// that passes a mask of -1 on to slot 31 (vphysics.dll 0x18000a3d0 in 2026.12.03)
		constexpr int TraceBoxSlot = 32;
		/// VCollideLoad(vcollide_t*, int solidCount, const char* buffer, int size, bool swap) and VCollideUnload
		constexpr int VCollideLoadSlot = 36;
		constexpr int VCollideUnloadSlot = 37;
		// vcollide_t: solid count (15 bits), solids, key values
		constexpr std::ptrdiff_t CollideSolids = 0x8;
		constexpr std::ptrdiff_t CollideKeyValues = 0x10;
		// IPhysicsEnvironment
		constexpr int IsCollisionModelUsedSlot = 55;
		/// vphysics drops a triangle smaller than 7.75e-4 square inches with a warning
		constexpr double SmallestTriangle = 1e-3;
		/// How far under a sea a column's top is when its physics is coarse
		constexpr double DeepSeaFloor = 512.0;

		using GetCallbackFlagsFn = unsigned short (*)(void* object);
		using SetCallbackFlagsFn = void (*)(void* object, unsigned short flags);
		using SetContentsFn = void (*)(void* object, unsigned int contents);
		using IsCollisionModelUsedFn = bool (*)(void* environment, void* collide);

		struct Body
		{
			void* object = nullptr;
			void* collide = nullptr;
			/// Made for the object, destroyed with it. Instances' are their shapes'
			bool owned = true;
		};

		/// A body's collide, kept until the environment's dead objects no longer use it
		struct Retired
		{
			void* collide = nullptr;
			bool owned = true;
			std::shared_ptr<const InstanceShapes> shapes;
		};

		struct State
		{
			void* environment = nullptr;
			void* worldEntity = nullptr;
			std::shared_ptr<const level::Level> level;
			std::shared_ptr<const InstanceShapes> shapes;
			std::vector<Body> bodies;
			std::vector<Retired> retired;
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
			// deep under a sea, every few samples: a soup costs vphysics about 150 bytes a triangle
			std::uint32_t step = level::Submerged(level, column, DeepSeaFloor) ? std::max(last / 2, 1u) : 1u;
			int triangles = 0;
			auto local = [&](std::uint32_t i, std::uint32_t j) {
				auto p = level.SamplePoint(column, i, j) - corner;
				return Vector3f{static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
			};
			for (std::uint32_t j = 0; j < last; j += step)
			{
				for (std::uint32_t i = 0; i < last; i += step)
				{
					if (level.IsHole(column, i, j))
						continue;
					auto i1 = std::min(i + step, last), j1 = std::min(j + step, last);
					auto p00 = local(i, j), p10 = local(i1, j), p11 = local(i1, j1), p01 = local(i, j1);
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

		void* MakeObject(State& state, void* collide, int surface, unsigned contents, const math::Vector3d& corner, const char* name,
			const math::Vector3f& turned = {}, bool owned = true)
		{
			auto* environment = state.environment;
			// a client's physics is in its frame, and moves with it
			auto origin = corner - engine::ClientFrame().value_or(math::Vector3d{});
			Vector3f position{static_cast<float>(origin.x), static_cast<float>(origin.y), static_cast<float>(origin.z)};
			Vector3f angles{turned.x, turned.y, turned.z};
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
				DoublePhysicsObjects()->SetPosition(static_cast<GamePhysicsObject*>(object), origin, {turned.x, turned.y, turned.z}, true);
			state.bodies.push_back({object, collide, owned});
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
			int instances = 0;
			if (state.shapes)
			{
				for (const auto& instance : level.instances)
				{
					if (!(instance.flags & gmxmap::InstanceSolid))
						continue;
					auto* collide = const_cast<void*>(state.shapes->Collide(instance.model));
					if (!collide)
						continue;
					math::Vector3d origin{instance.origin[0], instance.origin[1], instance.origin[2]};
					if (MakeObject(state, collide, state.shapes->Surface(instance.model), gmxmap::ContentsSolid, origin, "gmx instance",
							level::InstanceAngles(instance), false))
						++instances;
				}
			}
			Log::Info("map {}: {} hulls, {} ground columns and {} instances in {} static objects, in {:.0f} ms", level.name, hullCount,
				columns, instances, state.bodies.size(),
				std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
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
		std::erase_if(state.retired, [&](const Retired& retired) {
			if (Virtual<IsCollisionModelUsedFn>(environment, IsCollisionModelUsedSlot)(environment, retired.collide))
				return false;
			if (retired.owned)
				Virtual<void (*)(void*, void*)>(collision, DestroyCollideSlot)(collision, retired.collide);
			return true;
		});

		auto level = level::CurrentLevel();
		if (level == state.level)
			return;
		for (auto& body : state.bodies)
		{
			Virtual<DestroyObjectFn>(environment, DestroyObjectSlot)(environment, body.object);
			state.retired.push_back({body.collide, body.owned, body.owned ? nullptr : state.shapes});
		}
		state.bodies.clear();
		state.level.reset();
		state.shapes.reset();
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
		state.shapes = LevelInstanceShapes();
		Make(state, *level);
	}

	InstanceShapes::~InstanceShapes()
	{
		auto* collision = PhysicsInterfaces().collision;
		for (auto& model : models_)
		{
			if (model.collide && collision)
				Virtual<void (*)(void*, void*)>(collision, VCollideUnloadSlot)(collision, model.vcollide);
		}
	}

	std::shared_ptr<const InstanceShapes> LevelInstanceShapes()
	{
		static std::mutex mutex;
		static std::weak_ptr<const level::Level> loadedFor;
		static std::shared_ptr<const InstanceShapes> loaded;
		auto level = level::CurrentLevel();
		std::scoped_lock lock(mutex);
		if (!level)
		{
			loaded.reset();
			loadedFor.reset();
			return nullptr;
		}
		if (loaded && loadedFor.lock() == level)
			return loaded;
		const auto& interfaces = PhysicsInterfaces();
		if (!interfaces.collision || !interfaces.surfaceProps)
			return nullptr;
		auto started = std::chrono::steady_clock::now();
		auto shapes = std::make_shared<InstanceShapes>();
		shapes->models_.resize(level->models.size());
		std::vector<bool> wanted(level->models.size());
		for (const auto& instance : level->instances)
		{
			if (instance.flags & gmxmap::InstanceSolid)
				wanted[instance.model] = true;
		}
		int loadedCount = 0;
		for (std::size_t m = 0; m < level->models.size(); ++m)
		{
			const auto& record = level->models[m];
			if (!wanted[m] || record.kind != gmxmap::StudioModel)
				continue;
			auto path = client::Normalized(level->String(record.name));
			if (path.ends_with(".mdl"))
				path.resize(path.size() - 4);
			auto bytes = client::ReadGameFile(path + ".phy");
			// phyheader_t: its size, id, solid count and checksum
			if (!bytes || bytes->size() < 16)
				continue;
			std::int32_t headerSize = 0, solidCount = 0;
			std::memcpy(&headerSize, bytes->data(), 4);
			std::memcpy(&solidCount, bytes->data() + 8, 4);
			if (headerSize < 16 || static_cast<std::size_t>(headerSize) >= bytes->size() || solidCount < 1)
				continue;
			auto& model = shapes->models_[m];
			Virtual<void (*)(void*, void*, int, const char*, int, bool)>(interfaces.collision, VCollideLoadSlot)(interfaces.collision,
				model.vcollide, solidCount, reinterpret_cast<const char*>(bytes->data() + headerSize),
				static_cast<int>(bytes->size() - static_cast<std::size_t>(headerSize)), false);
			void** solids = nullptr;
			std::memcpy(&solids, model.vcollide + CollideSolids, sizeof(solids));
			std::uint16_t count = 0;
			std::memcpy(&count, model.vcollide, sizeof(count));
			if (!solids || (count & 0x7fff) == 0)
				continue;
			model.collide = solids[0];
			// the solid's surfaceprop, as the model's $surfaceprop names it
			const char* keys = nullptr;
			std::memcpy(&keys, model.vcollide + CollideKeyValues, sizeof(keys));
			std::string surface = "default";
			if (keys)
			{
				std::string_view text(keys);
				if (auto at = text.find("\"surfaceprop\""); at != std::string_view::npos)
				{
					auto open = text.find('"', at + 13);
					auto close = open == std::string_view::npos ? open : text.find('"', open + 1);
					if (close != std::string_view::npos)
						surface = std::string(text.substr(open + 1, close - open - 1));
				}
			}
			model.surface = std::max(0, Virtual<GetSurfaceIndexFn>(interfaces.surfaceProps, GetSurfaceIndexSlot)(interfaces.surfaceProps,
				surface.c_str()));
			++loadedCount;
		}
		Log::Info("map {}: {} instance models' collision loaded in {:.0f} ms", level->name, loadedCount,
			std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
		loaded = shapes;
		loadedFor = level;
		return loaded;
	}

	void TraceCollide(const std::byte* ray, const void* collide, const math::Vector3f& angles, std::byte* trace)
	{
		auto* collision = PhysicsInterfaces().collision;
		if (!collision || !collide)
			return;
		Vector3f origin{0.0f, 0.0f, 0.0f};
		Vector3f turned{angles.x, angles.y, angles.z};
		Virtual<void (*)(void*, const std::byte*, const void*, const Vector3f*, const Vector3f*, std::byte*)>(collision, TraceBoxSlot)(
			collision, ray, collide, &origin, &turned, trace);
	}
}
