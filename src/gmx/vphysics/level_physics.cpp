#include "gmx/vphysics/level_physics.h"

#include "gmx/client/game_files.h"
#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/level/level.h"
#include "gmx/log.h"
#include "gmx/memory/code.h"
#include "gmx/platform/process.h"
#include "gmx/vphysics/client_world.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/ivp.h"
#include "gmx/vphysics/ivp_sites.h"
#include "gmx/vphysics/level_physics_sites.h"
#include "gmx/vphysics/shadow_sites.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/static_objects.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <chrono>
#include <cmath>
#include <deque>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <string_view>
#include <memory>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <type_traits>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		/// vphysics drops a triangle smaller than 7.75e-4 square inches with a warning
		constexpr double SmallestTriangle = 1e-3;
		/// How far under a sea a column's top is when its physics is coarse
		constexpr double DeepSeaFloor = 512.0;
		/// fluid_t: index, surfaceprop[512], then fluidparams_t from its surface plane on, 8-byte aligned
		constexpr std::size_t FluidSize = 0x400;

		/// sites:: interface slots and layouts, read once
		struct Slots
		{
			int convexFromVerts = 0;
			int polysoupCreate = 0;
			int polysoupDestroy = 0;
			int polysoupAddTriangle = 0;
			int convertPolysoupToCollide = 0;
			int convertConvexToCollide = 0;
			int traceBox = 0;
			int vcollideLoad = 0;
			int vcollideUnload = 0;
			std::ptrdiff_t collideSolids = 0;
			std::ptrdiff_t collideKeyValues = 0;
			int isCollisionModelUsed = 0;
			int blockName = 0;
			int finished = 0;
			int parseFluid = 0;
			int skipBlock = 0;
			std::ptrdiff_t fluidParams = 0;
		};

		/// Null, with the reason logged once, where this build's aren't known. Everything below the entry points runs only
		/// once they have them
		const Slots* KnownSlots()
		{
			static const std::optional<Slots> known = []() -> std::optional<Slots> {
				std::optional<std::string> error;
				auto get = [&](const auto& value) {
					auto got = value.Get();
					if (!got && !error)
						error = got.error();
					return got ? *got : std::remove_cvref_t<decltype(*got)>{};
				};
				Slots slots{
					.convexFromVerts = get(sites::ConvexFromVertsSlot),
					.polysoupCreate = get(sites::PolysoupCreateSlot),
					.polysoupDestroy = get(sites::PolysoupDestroySlot),
					.polysoupAddTriangle = get(sites::PolysoupAddTriangleSlot),
					.convertPolysoupToCollide = get(sites::ConvertPolysoupToCollideSlot),
					.convertConvexToCollide = get(sites::ConvertConvexToCollideSlot),
					.traceBox = get(sites::TraceBoxSlot),
					.vcollideLoad = get(sites::VCollideLoadSlot),
					.vcollideUnload = get(sites::VCollideUnloadSlot),
					.collideSolids = get(sites::CollideSolids),
					.collideKeyValues = get(sites::CollideKeyValues),
					.isCollisionModelUsed = get(sites::IsCollisionModelUsedSlot),
					.blockName = get(sites::BlockNameSlot),
					.finished = get(sites::FinishedSlot),
					.parseFluid = get(sites::ParseFluidSlot),
					.skipBlock = get(sites::SkipBlockSlot),
					.fluidParams = get(sites::FluidParams),
				};
				if (error)
				{
					Log::Error("level physics: {}", *error);
					return std::nullopt;
				}
				return slots;
			}();
			return known ? &*known : nullptr;
		}

		/// A tile's colliding meshes are made into objects by the squares this wide their middles are in
		constexpr double MeshPiece = 2048.0;

		/// A sea's physics is cut into boxes this wide at most, a stock map's extent
		constexpr double SeaPiece = 32768.0;
		constexpr int MaxSeaBoxes = 65536;

		using GetCallbackFlagsFn = unsigned short (*)(void* object);
		using SetCallbackFlagsFn = void (*)(void* object, unsigned short flags);
		using SetContentsFn = void (*)(void* object, unsigned int contents);
		using IsCollisionModelUsedFn = bool (*)(void* environment, void* collide);

		/// How near the player a client keeps the map's objects, on either axis, and how far the player goes before they're placed again
		constexpr double ClientReach = 65536.0;
		constexpr double ClientReplace = 8192.0;
		/// How long a frame spends placing them again, one at least
		constexpr auto ClientPlaceTime = std::chrono::milliseconds(2);
		/// How often the client's moving objects are looked at for any out of reach
		constexpr auto ClientSleepCheck = std::chrono::seconds(1);

		/// A server makes the map's objects around its players and its awake objects, in square cells this wide: those
		/// within ReachCells of theirs, a few a tick, and lets go of those past KeepCells
		constexpr double CellSize = 4096.0;
		constexpr int ReachCells = 4;
		constexpr int KeepCells = 6;
		/// Before each step, what an awake object can reach in it is made at once if it isn't yet: its radius, twice what
		/// its speed carries it, and GuardMargin. GuardReach where its size and speed can't be read, at most MaxGuardReach
		constexpr double GuardMargin = 128.0;
		constexpr double GuardReach = 4096.0;
		constexpr double MaxGuardReach = 65536.0;
		constexpr auto ServerPlaceTime = std::chrono::milliseconds(2);
		/// About how much collision a server keeps for objects it let go, in triangles. The longest let go is freed first
		constexpr std::size_t IdleBudget = 1'000'000;
		/// The environment's delete queue may still have an object let go this recently
		constexpr auto IdleAtLeast = std::chrono::seconds(2);
		constexpr int FreesPerFrame = 32;
		/// How far into DestroyObject sites::SilentDelete is looked for
		constexpr std::size_t DestroyObjectReach = 0x100;

		using Clock = std::chrono::steady_clock;

		/// A static object of the map's, made while it's in reach
		struct Placement
		{
			void* collide = nullptr;
			/// Makes collide when it's placed without one: the first time, and after it was freed. cost: about how many
			/// triangles it holds
			std::function<void*(std::size_t& cost)> make;
			/// make ran
			bool built = false;
			/// vphysics didn't make its object
			bool failed = false;
			std::size_t cost = 0;
			/// Destroyed with the map. Instances' are their shapes'
			bool owned = true;
			int surface = 0;
			/// Without, it keeps vphysics' own, as the engine leaves a world fluid's
			std::optional<unsigned> contents;
			math::Vector3d corner;
			math::Vector3f turned;
			const char* name = "";
			/// Its extent on x and y, in the world
			double min[2]{};
			double max[2]{};
			/// The sea it's the water of, else -1
			int sea = -1;
			void* object = nullptr;
			void* fluid = nullptr;
			/// The server's cells it's in, from its low corner's to its high corner's
			std::int32_t cellMin[2]{};
			std::int32_t cellMax[2]{};
			/// When the server let it go, keeping its collide
			std::optional<Clock::time_point> idleSince;
		};

		/// A sea stays once it's made: vphysics tells the game what floated in it left with its fluid controller already gone
		bool Releasable(const Placement& placement)
		{
			return placement.object && placement.sea < 0;
		}

		/// Placed, or with nothing to place
		bool Done(const Placement& placement)
		{
			return placement.object || placement.failed || (placement.built && !placement.collide);
		}

		struct CellKey
		{
			std::int32_t x = 0;
			std::int32_t y = 0;
			auto operator<=>(const CellKey&) const = default;
		};

		struct CellHash
		{
			std::size_t operator()(const CellKey& key) const
			{
				auto mix = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(key.x)) << 32 | static_cast<std::uint32_t>(key.y)) *
					0x9E3779B97F4A7C15ull;
				return static_cast<std::size_t>(mix ^ (mix >> 29));
			}
		};

		struct Cell
		{
			std::vector<std::uint32_t> placements;
			/// How many of them aren't done
			std::uint32_t missing = 0;
		};

		std::int32_t CellIndex(double coordinate)
		{
			return static_cast<std::int32_t>(std::clamp(std::floor(coordinate / CellSize), -1073741824.0, 1073741823.0));
		}

		/// CPhysicsObject's silent delete flag (sites::SilentDelete)
		struct SilentFlag
		{
			std::ptrdiff_t offset = 0;
			std::uint8_t bit = 0;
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
			/// The client's, else the server's
			bool client = false;
			void* environment = nullptr;
			void* worldEntity = nullptr;
			std::shared_ptr<const level::Level> level;
			std::shared_ptr<const InstanceShapes> shapes;
			std::vector<Placement> placements;
			std::vector<Retired> retired;
			/// The player's place they were last placed for
			std::optional<math::Vector3d> placedAround;
			bool placed = false;
			/// Placements still to make or let go for that place, the next at the back
			std::vector<std::size_t> pending;
			std::chrono::steady_clock::time_point sleepChecked;

			/// The server's, unless -gmx_all_collision: placed around its players and awake objects, by cell
			bool aroundActivity = false;
			const SilentFlag* silent = nullptr;
			std::unordered_map<CellKey, Cell, CellHash> cells;
			/// Cells to place, by how many cells from the nearest player or awake object they are
			std::unordered_map<CellKey, int, CellHash> wanted;
			/// Cells whose placements stay
			std::unordered_set<CellKey, CellHash> kept;
			/// The players' and awake objects' cells they're for
			std::vector<CellKey> centres;
			/// Placements to let go, before pending is placed
			std::vector<std::size_t> going;
			/// Cells placed at once before a step
			std::vector<CellKey> forced;
			/// Placements let go with their collides kept, the first let go first
			std::deque<std::size_t> idle;
			std::size_t idleCost = 0;
			std::vector<void*> active;
		};

		/// One per environment: the game's own server has its own beside its client's
		State& Current(bool client)
		{
			static State states[2] = {State{.client = false}, State{.client = true}};
			return states[client ? 1 : 0];
		}

		std::atomic<void* const*> clientEnvironmentGlobal = nullptr;

		/// IPhysicsFluidController::GetSurfacePlane(Vector* normal, float* dist)
		using GetSurfacePlaneFn = void (*)(void* fluid, float* normal, float* dist);
		constexpr int GetSurfacePlaneSlot = 3;

		/// The client's seas' fluids, whose surface planes go back relative to the client frame
		struct ClientFluids
		{
			std::mutex mutex;
			std::unordered_set<const void*> fluids;
			std::optional<Detour> detour;
			GetSurfacePlaneFn original = nullptr;
			bool tried = false;
		};

		ClientFluids& Fluids()
		{
			static ClientFluids fluids;
			return fluids;
		}

		void GetSurfacePlaneHook(void* fluid, float* normal, float* dist)
		{
			auto& fluids = Fluids();
			fluids.original(fluid, normal, dist);
			auto frame = ClientWorldFrame();
			if (!frame || !normal || !dist)
				return;
			{
				std::scoped_lock lock(fluids.mutex);
				if (!fluids.fluids.contains(fluid))
					return;
			}
			*dist = static_cast<float>(*dist - (normal[0] * frame->x + normal[1] * frame->y + normal[2] * frame->z));
		}

		/// A client sea's fluid, its surface at surface. The first hooks GetSurfacePlane if the slot gives that plane
		void AddClientFluid(void* fluid, double surface)
		{
			auto& fluids = Fluids();
			std::scoped_lock lock(fluids.mutex);
			fluids.fluids.insert(fluid);
			if (fluids.tried)
				return;
			fluids.tried = true;
			auto* function = (*static_cast<void* const* const*>(fluid))[GetSurfacePlaneSlot];
			float normal[3] = {}, dist = 0.0f;
			reinterpret_cast<GetSurfacePlaneFn>(function)(fluid, normal, &dist);
			if (normal[0] != 0.0f || normal[1] != 0.0f || normal[2] != 1.0f || std::abs(dist - surface) > 1.0)
			{
				Log::Warning("client physics: IPhysicsFluidController slot {} isn't GetSurfacePlane, splashes far up are off", GetSurfacePlaneSlot);
				return;
			}
			// out of GMX's switch, as the client's fluids come and go with its levels
			Detour::SwitchRole role(false);
			auto detour = Detour::Create(function, reinterpret_cast<void*>(&GetSurfacePlaneHook));
			if (!detour)
				return Log::Warning("client physics: {}", detour.error());
			fluids.original = detour->Original<GetSurfacePlaneFn>();
			if (auto enabled = detour->Enable(); !enabled)
				return Log::Warning("client physics: {}", enabled.error());
			fluids.detour.emplace(std::move(*detour));
		}

		void RemoveClientFluid(const void* fluid)
		{
			auto& fluids = Fluids();
			std::scoped_lock lock(fluids.mutex);
			fluids.fluids.erase(fluid);
		}

		int SurfaceOf(const level::Level& level, std::uint32_t material)
		{
			return material < level.surfaceIndices.size() ? level.surfaceIndices[material] : 0;
		}

		void* HullsCollide(void* collision, const level::Level& level, const std::vector<std::uint32_t>& hulls, std::size_t& cost)
		{
			const auto& slots = *KnownSlots();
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
				cost += pointers.size();
				auto* convex = Virtual<void* (*)(void*, Vector3f**, int)>(collision, slots.convexFromVerts)(collision, pointers.data(),
					static_cast<int>(pointers.size()));
				if (convex)
					convexes.push_back(convex);
			}
			if (convexes.empty())
				return nullptr;
			// it frees the convexes
			return Virtual<void* (*)(void*, void**, int)>(collision, slots.convertConvexToCollide)(collision, convexes.data(),
				static_cast<int>(convexes.size()));
		}

		void* ColumnCollide(void* collision, const level::Level& level, const level::Column& column, const math::Vector3d& corner,
			std::size_t& cost)
		{
			const auto& slots = *KnownSlots();
			auto* soup = Virtual<void* (*)(void*)>(collision, slots.polysoupCreate)(collision);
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
							slots.polysoupAddTriangle)(collision, soup, triangle[0], triangle[1], triangle[2], 0);
						++triangles;
					}
				}
			}
			void* collide = nullptr;
			if (triangles)
				collide = Virtual<void* (*)(void*, void*, bool)>(collision, slots.convertPolysoupToCollide)(collision, soup, false);
			Virtual<void (*)(void*, void*)>(collision, slots.polysoupDestroy)(collision, soup);
			cost = static_cast<std::size_t>(triangles);
			return collide;
		}

		/// Colliding meshes' triangles, relative to their tile's corner
		void* MeshesCollide(void* collision, const level::Level& level, const std::vector<std::uint32_t>& meshes, std::size_t& cost)
		{
			const auto& slots = *KnownSlots();
			auto* soup = Virtual<void* (*)(void*)>(collision, slots.polysoupCreate)(collision);
			if (!soup)
				return nullptr;
			int triangles = 0;
			for (auto index : meshes)
			{
				const auto& mesh = level.meshes[index];
				auto point = [&](std::uint32_t i) {
					const auto shape = level.Shape(mesh.vertexFirst + level.indices[mesh.indexFirst + i]);
					return Vector3f{shape.position[0], shape.position[1], shape.position[2]};
				};
				for (std::uint32_t t = 0; t + 2 < mesh.indexCount; t += 3)
				{
					Virtual<void (*)(void*, void*, const Vector3f&, const Vector3f&, const Vector3f&, int)>(collision, slots.polysoupAddTriangle)(
						collision, soup, point(t), point(t + 1), point(t + 2), 0);
					++triangles;
				}
			}
			void* collide = nullptr;
			if (triangles)
				collide = Virtual<void* (*)(void*, void*, bool)>(collision, slots.convertPolysoupToCollide)(collision, soup, false);
			Virtual<void (*)(void*, void*)>(collision, slots.polysoupDestroy)(collision, soup);
			cost = static_cast<std::size_t>(triangles);
			return collide;
		}

		/// A sea's fluid as vbsp writes a water volume's (water surface, damping 0.01, no current), filled in by vphysics' own
		/// parser. False if it won't parse
		bool SeaFluid(void* collision, const gmxmap::Sea& sea, double surface, std::byte* fluid)
		{
			const auto& slots = *KnownSlots();
			auto text = std::format("fluid\n{{\n\"index\" \"1\"\n\"surfaceprop\" \"water\"\n\"damping\" \"0.01\"\n\"contents\" \"{}\"\n"
				"\"surfaceplane\" \"0 0 1 {}\"\n\"currentvelocity\" \"0 0 0\"\n}}\n", sea.contents, surface);
			auto* parser = Virtual<void* (*)(void*, const char*)>(collision, PhysicsSlots().keyParserCreate)(collision, text.c_str());
			if (!parser)
				return false;
			bool parsed = false;
			while (!Virtual<bool (*)(void*)>(parser, slots.finished)(parser))
			{
				std::string_view block = Virtual<const char* (*)(void*)>(parser, slots.blockName)(parser);
				if (block == "fluid" && !parsed)
				{
					Virtual<void (*)(void*, void*, void*)>(parser, slots.parseFluid)(parser, fluid, nullptr);
					parsed = true;
				}
				else
					Virtual<void (*)(void*)>(parser, slots.skipBlock)(parser);
			}
			Virtual<void (*)(void*, void*)>(collision, PhysicsSlots().keyParserDestroy)(collision, parser);
			return parsed;
		}

		/// A placement's static object, the world entity's, and a sea's fluid with its surface where the physics has it
		void Place(State& state, Placement& placement)
		{
			const auto& slots = *KnownSlots();
			auto* environment = state.environment;
			if (!placement.built)
			{
				placement.cost = 0;
				placement.collide = placement.make ? placement.make(placement.cost) : nullptr;
				placement.built = true;
			}
			if (!placement.collide)
				return;
			auto origin = placement.corner;
			Vector3f position{static_cast<float>(origin.x), static_cast<float>(origin.y), static_cast<float>(origin.z)};
			Vector3f angles{placement.turned.x, placement.turned.y, placement.turned.z};
			// as PhysCreateWorld_Shared makes the world's, from g_PhysDefaultObjectParams
			ObjectParams params;
			params.damping = 0.1f;
			params.rotDamping = 0.1f;
			params.rotInertiaLimit = 0.05f;
			params.name = placement.name;
			params.gameData = state.worldEntity;
			WorldPlacement world;
			auto* object = Virtual<CreatePolyObjectFn>(environment, PhysicsSlots().createPolyObjectStatic)(environment, placement.collide,
				placement.surface, &position, &angles, &params);
			if (!object)
			{
				placement.failed = true;
				return;
			}
			auto flags = Virtual<GetCallbackFlagsFn>(object, PhysicsSlots().getCallbackFlags)(object);
			Virtual<SetCallbackFlagsFn>(object, PhysicsSlots().setCallbackFlags)(object, static_cast<unsigned short>(flags | FluidTouchCallback));
			if (placement.contents)
				Virtual<SetContentsFn>(object, PhysicsSlots().setContents)(object, *placement.contents);
			// made through float metres: far out it goes where the double says
			if (DoublePhysicsObjects() && IsFar(origin))
				DoublePhysicsObjects()->SetPosition(static_cast<GamePhysicsObject*>(object), origin,
					{placement.turned.x, placement.turned.y, placement.turned.z}, true);
			placement.object = object;
			if (placement.sea < 0)
				return;
			const auto& sea = state.level->seas[static_cast<std::size_t>(placement.sea)];
			alignas(16) std::byte fluid[FluidSize]{};
			if (!SeaFluid(PhysicsInterfaces().collision, sea, sea.surface, fluid))
				return;
			placement.fluid = Virtual<void* (*)(void*, void*, void*)>(environment, PhysicsSlots().createFluidController)(environment, object,
				fluid + slots.fluidParams);
			if (placement.fluid && state.client)
				AddClientFluid(placement.fluid, sea.surface);
		}

		void Unplace(State& state, Placement& placement)
		{
			// what lies on it stays asleep
			if (placement.object && state.silent)
				*(static_cast<std::uint8_t*>(placement.object) + state.silent->offset) |= state.silent->bit;
			// the fluid before its object
			if (placement.fluid)
			{
				RemoveClientFluid(placement.fluid);
				Virtual<void (*)(void*, void*)>(state.environment, PhysicsSlots().destroyFluidController)(state.environment, placement.fluid);
			}
			if (placement.object)
				Virtual<DestroyObjectFn>(state.environment, PhysicsSlots().destroyObject)(state.environment, placement.object);
			placement.fluid = nullptr;
			placement.object = nullptr;
		}

		/// Whether it's in reach of a player there, or of none
		bool Wanted(const Placement& placement, const std::optional<math::Vector3d>& around)
		{
			return !around || (placement.max[0] > around->x - ClientReach && placement.min[0] < around->x + ClientReach &&
				placement.max[1] > around->y - ClientReach && placement.min[1] < around->y + ClientReach);
		}

		/// The client's moving objects out of its placements' reach go to sleep, before what holds them up is let go: there's
		/// nothing out there for them to land on. They wake when something touches them again
		void SleepOutOfReach(State& state)
		{
			state.sleepChecked = std::chrono::steady_clock::now();
			auto objects = DoublePhysicsObjects();
			const auto& around = state.placedAround;
			if (!state.client || !around || !objects)
				return;
			const auto& slots = PhysicsSlots();
			int count = 0;
			auto* const* list = Virtual<GetObjectListFn>(state.environment, slots.getObjectList)(state.environment, &count);
			for (int i = 0; list && i < count; ++i)
			{
				auto* object = list[i];
				if (Virtual<IsStaticFn>(object, slots.isStatic)(object) || Virtual<bool (*)(const void*)>(object, slots.isAsleep)(object))
					continue;
				auto at = objects->GetPosition(static_cast<GamePhysicsObject*>(object)).position;
				if (std::abs(at.x - around->x) < ClientReach && std::abs(at.y - around->y) < ClientReach)
					continue;
				Virtual<void (*)(void*)>(object, slots.sleep)(object);
			}
		}

		/// A client in a game makes the placements in reach of its player and lets the rest go, a server makes them all. The
		/// first time all at once, after that a few a frame: what's out of reach goes first, then the nearest are made
		void PlaceInReach(State& state, const std::optional<math::Vector3d>& player)
		{
			bool reaching = state.client && player;
			bool first = !state.placed;
			bool moved = reaching && (!state.placedAround || std::abs(player->x - state.placedAround->x) >= ClientReplace ||
				std::abs(player->y - state.placedAround->y) >= ClientReplace);
			if (first || moved)
			{
				state.placed = true;
				state.placedAround = reaching ? player : std::nullopt;
				const auto& around = state.placedAround;
				std::vector<std::pair<double, std::size_t>> making;
				std::vector<std::size_t> going;
				for (std::size_t i = 0; i < state.placements.size(); ++i)
				{
					const auto& placement = state.placements[i];
					bool wanted = Wanted(placement, around);
					if (!wanted && Releasable(placement))
						going.push_back(i);
					else if (wanted && !placement.object)
					{
						double dx = around ? std::max({placement.min[0] - around->x, 0.0, around->x - placement.max[0]}) : 0.0;
						double dy = around ? std::max({placement.min[1] - around->y, 0.0, around->y - placement.max[1]}) : 0.0;
						making.emplace_back(dx * dx + dy * dy, i);
					}
				}
				std::ranges::sort(making, std::greater{});
				SleepOutOfReach(state);
				state.pending.clear();
				for (const auto& [distance, index] : making)
					state.pending.push_back(index);
				state.pending.insert(state.pending.end(), going.begin(), going.end());
			}
			auto started = std::chrono::steady_clock::now();
			bool unplaced = false;
			for (int done = 0; !state.pending.empty(); ++done)
			{
				if (!first && done > 0 && std::chrono::steady_clock::now() - started > ClientPlaceTime)
					break;
				auto& placement = state.placements[state.pending.back()];
				state.pending.pop_back();
				bool wanted = Wanted(placement, state.placedAround);
				if (Releasable(placement) && !wanted)
				{
					Unplace(state, placement);
					unplaced = true;
				}
				else if (!placement.object && wanted)
					Place(state, placement);
			}
			// what was let go woke what lay on it, before the next step can move it
			if (reaching && (unplaced || started - state.sleepChecked >= ClientSleepCheck))
				SleepOutOfReach(state);
		}

		void Add(State& state, void* collide, int surface, std::optional<unsigned> contents, const math::Vector3d& corner, double x0, double y0,
			double x1, double y1, const char* name, const math::Vector3f& turned = {}, bool owned = true, int sea = -1)
		{
			Placement placement;
			placement.collide = collide;
			placement.owned = owned;
			placement.surface = surface;
			placement.contents = contents;
			placement.corner = corner;
			placement.turned = turned;
			placement.name = name;
			placement.min[0] = x0;
			placement.min[1] = y0;
			placement.max[0] = x1;
			placement.max[1] = y1;
			placement.sea = sea;
			placement.built = true;
			state.placements.push_back(placement);
		}

		/// As Add, the collide made by make when it's placed without one
		void AddLater(State& state, std::function<void*(std::size_t& cost)> make, int surface, unsigned contents, const math::Vector3d& corner,
			double x0, double y0, double x1, double y1, const char* name)
		{
			Add(state, nullptr, surface, contents, corner, x0, y0, x1, y1, name);
			state.placements.back().make = std::move(make);
			state.placements.back().built = false;
		}

		/// Each sea as boxes of water from its bottom to its surface, over the parts of its rectangle the ground dips under,
		/// floating what's in them. The number of boxes
		int MakeSeas(State& state, const level::Level& level)
		{
			const auto& interfaces = PhysicsInterfaces();
			auto* collision = interfaces.collision;
			int water = interfaces.surfaceProps ? Virtual<GetSurfaceIndexFn>(interfaces.surfaceProps, PhysicsSlots().getSurfaceIndex)(interfaces.surfaceProps, "water") : 0;
			int made = 0;
			// whether water's over the ground anywhere in a square: a column there dips under the surface, or there's none
			auto wet = [&](const gmxmap::Sea& sea, double x0, double y0, double x1, double y1) {
				for (auto cy = level.TileIndexOf(y0); cy <= level.TileIndexOf(std::nextafter(y1, y0)); ++cy)
				{
					for (auto cx = level.TileIndexOf(x0); cx <= level.TileIndexOf(std::nextafter(x1, x0)); ++cx)
					{
						const auto* column = level.ColumnAt(cx, cy);
						if (!column || column->record.heightMin * level.world.heightScale + level.world.heightOffset < sea.surface)
							return true;
					}
				}
				return false;
			};
			// a sea can reach far past the map, and is only made around what the map has, a box further at most
			double extentMin[2] = {1e300, 1e300}, extentMax[2] = {-1e300, -1e300};
			auto grow = [&](double x0, double y0, double x1, double y1) {
				extentMin[0] = std::min(extentMin[0], x0);
				extentMin[1] = std::min(extentMin[1], y0);
				extentMax[0] = std::max(extentMax[0], x1);
				extentMax[1] = std::max(extentMax[1], y1);
			};
			for (const auto& column : level.columns)
			{
				double x = column.record.index[0] * level.world.tileSize, y = column.record.index[1] * level.world.tileSize;
				grow(x, y, x + level.world.tileSize, y + level.world.tileSize);
			}
			for (const auto& tile : level.tiles)
			{
				auto bounds = level.BoundsOf(tile);
				grow(bounds.min.x, bounds.min.y, bounds.max.x, bounds.max.y);
			}
			for (std::size_t s = 0; s < level.seas.size(); ++s)
			{
				auto sea = level.seas[s];
				sea.areaMin[0] = std::max(sea.areaMin[0], extentMin[0] - SeaPiece);
				sea.areaMin[1] = std::max(sea.areaMin[1], extentMin[1] - SeaPiece);
				sea.areaMax[0] = std::min(sea.areaMax[0], extentMax[0] + SeaPiece);
				sea.areaMax[1] = std::min(sea.areaMax[1], extentMax[1] + SeaPiece);
				if (!(sea.areaMax[0] > sea.areaMin[0] && sea.areaMax[1] > sea.areaMin[1] && sea.surface > sea.bottom))
					continue;
				alignas(16) std::byte fluid[FluidSize]{};
				if (!SeaFluid(collision, sea, sea.surface, fluid))
					continue;
				// in pieces a stock map's size at most, over the squares where it's over the ground
				for (double y = std::floor(sea.areaMin[1] / SeaPiece) * SeaPiece; y < sea.areaMax[1]; y += SeaPiece)
				{
					for (double x = std::floor(sea.areaMin[0] / SeaPiece) * SeaPiece; x < sea.areaMax[0]; x += SeaPiece)
					{
						double x0 = std::max(x, sea.areaMin[0]), x1 = std::min(x + SeaPiece, sea.areaMax[0]);
						double y0 = std::max(y, sea.areaMin[1]), y1 = std::min(y + SeaPiece, sea.areaMax[1]);
						if (x1 <= x0 || y1 <= y0 || !wet(sea, x0, y0, x1, y1))
							continue;
						if (made >= MaxSeaBoxes)
						{
							Log::Warning("map {}: its seas need more than {} boxes, the rest has no water physics", level.name, MaxSeaBoxes);
							return made;
						}
						double halfX = (x1 - x0) * 0.5, halfY = (y1 - y0) * 0.5;
						Vector3f mins{static_cast<float>(-halfX), static_cast<float>(-halfY), 0.0f};
						Vector3f maxs{static_cast<float>(halfX), static_cast<float>(halfY), static_cast<float>(sea.surface - sea.bottom)};
						auto* collide = Virtual<void* (*)(void*, const Vector3f*, const Vector3f*)>(collision, PhysicsSlots().bBoxToCollide)(collision, &mins, &maxs);
						if (!collide)
							continue;
						Add(state, collide, std::max(water, 0), std::nullopt, {x0 + halfX, y0 + halfY, sea.bottom}, x0, y0, x1, y1, "gmx sea", {}, true,
							static_cast<int>(s));
						++made;
					}
				}
			}
			return made;
		}

		void Make(State& state, const level::Level& level)
		{
			auto start = std::chrono::steady_clock::now();
			int hullCount = 0, meshCount = 0;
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
				auto bounds = level.BoundsOf(tile);
				for (const auto& [key, hulls] : groups)
				{
					auto [contents, surface] = key;
					AddLater(state, [&level, hulls](std::size_t& cost) { return HullsCollide(PhysicsInterfaces().collision, level, hulls, cost); },
						surface, contents, corner, bounds.min.x, bounds.min.y, bounds.max.x, bounds.max.y, "gmx world");
					hullCount += static_cast<int>(hulls.size());
				}
				// one object per surface and MeshPiece square of the tile its meshes' middles are in, over what they cover: a
				// body that lands somewhere needs only those near it made at once
				struct MeshGroup
				{
					std::vector<std::uint32_t> meshes;
					partition::Bounds bounds{{1e300, 1e300, 1e300}, {-1e300, -1e300, -1e300}};
				};
				std::map<std::tuple<int, std::int64_t, std::int64_t>, MeshGroup> colliding;
				for (std::uint32_t m = 0; m < tile.meshCount; ++m)
				{
					auto index = tile.meshFirst + m;
					const auto& mesh = level.meshes[index];
					if (!(mesh.flags & gmxmap::MeshCollides))
						continue;
					const auto& local = level.meshBounds[index];
					auto square = [](double low, double high) { return static_cast<std::int64_t>(std::floor((low + high) * 0.5 / MeshPiece)); };
					auto& group = colliding[{SurfaceOf(level, mesh.material), square(local.min.x, local.max.x), square(local.min.y, local.max.y)}];
					group.meshes.push_back(index);
					for (std::size_t axis = 0; axis < 3; ++axis)
					{
						group.bounds.min[axis] = std::min(group.bounds.min[axis], local.min[axis]);
						group.bounds.max[axis] = std::max(group.bounds.max[axis], local.max[axis]);
					}
				}
				for (const auto& [key, group] : colliding)
				{
					auto low = corner + group.bounds.min;
					auto high = corner + group.bounds.max;
					AddLater(state,
						[&level, meshes = group.meshes](std::size_t& cost) { return MeshesCollide(PhysicsInterfaces().collision, level, meshes, cost); },
						std::get<0>(key), gmxmap::ContentsSolid, corner, low.x, low.y, high.x, high.y, "gmx mesh");
					meshCount += static_cast<int>(group.meshes.size());
				}
			}
			int columns = 0;
			for (const auto& column : level.columns)
			{
				math::Vector3d corner{column.record.index[0] * level.world.tileSize, column.record.index[1] * level.world.tileSize, 0.0};
				AddLater(state,
					[&level, &column, corner](std::size_t& cost) { return ColumnCollide(PhysicsInterfaces().collision, level, column, corner, cost); },
					SurfaceOf(level, column.record.material), gmxmap::ContentsSolid, corner, corner.x, corner.y, corner.x + level.world.tileSize,
					corner.y + level.world.tileSize, "gmx ground");
				++columns;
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
					auto radius = level::InstanceRadius(level, instance);
					Add(state, collide, state.shapes->Surface(instance.model), gmxmap::ContentsSolid, origin, origin.x - radius, origin.y - radius,
						origin.x + radius, origin.y + radius, "gmx instance", level::InstanceAngles(instance), false);
					++instances;
				}
			}
			int seas = MakeSeas(state, level);
			Log::Info("map {}: {} hulls, {} meshes, {} ground columns, {} instances and {} sea boxes in {} static objects, in {:.0f} ms", level.name,
				hullCount, meshCount, columns, instances, seas, state.placements.size(),
				std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
		}

		/// The environment's awake objects, into objects
		void ActiveObjects(void* environment, std::vector<void*>& objects)
		{
			const auto& slots = PhysicsSlots();
			auto count = Virtual<GetActiveObjectCountFn>(environment, slots.getActiveObjectCount)(environment);
			objects.resize(static_cast<std::size_t>(std::max(count, 0)));
			if (count > 0)
				Virtual<GetActiveObjectsFn>(environment, slots.getActiveObjects)(environment, objects.data());
		}

		/// Null where this build's isn't known
		const SilentFlag* FindSilentFlag(void* environment)
		{
			static const std::optional<SilentFlag> flag = [environment]() -> std::optional<SilentFlag> {
				const auto* function =
					static_cast<const std::byte*>((*static_cast<void* const* const*>(environment))[PhysicsSlots().destroyObject]);
				auto found = sites::SilentDelete.ResolveIn({function, DestroyObjectReach});
				if (!found)
				{
					Log::Warning("level physics: {}", found.error());
					return std::nullopt;
				}
				auto offset = found->Capture<std::int8_t>("flags");
				auto bit = found->Capture<std::uint8_t>("bit");
				if (!offset || !bit)
				{
					Log::Warning("level physics: {}", !offset ? offset.error() : bit.error());
					return std::nullopt;
				}
				return SilentFlag{*offset, *bit};
			}();
			return flag ? &*flag : nullptr;
		}

		template <class Fn>
		void ForEachCell(const Placement& placement, Fn&& fn)
		{
			for (auto y = placement.cellMin[1]; y <= placement.cellMax[1]; ++y)
			{
				for (auto x = placement.cellMin[0]; x <= placement.cellMax[0]; ++x)
					fn(CellKey{x, y});
			}
		}

		template <class Cells>
		bool InAny(const Placement& placement, const Cells& cells)
		{
			for (auto y = placement.cellMin[1]; y <= placement.cellMax[1]; ++y)
			{
				for (auto x = placement.cellMin[0]; x <= placement.cellMax[0]; ++x)
				{
					if (cells.contains(CellKey{x, y}))
						return true;
				}
			}
			return false;
		}

		void IndexCells(State& state)
		{
			for (std::size_t i = 0; i < state.placements.size(); ++i)
			{
				auto& placement = state.placements[i];
				placement.cellMin[0] = CellIndex(placement.min[0]);
				placement.cellMin[1] = CellIndex(placement.min[1]);
				placement.cellMax[0] = CellIndex(placement.max[0]);
				placement.cellMax[1] = CellIndex(placement.max[1]);
				ForEachCell(placement, [&](CellKey key) {
					auto& cell = state.cells[key];
					cell.placements.push_back(static_cast<std::uint32_t>(i));
					if (!Done(placement))
						++cell.missing;
				});
			}
		}

		/// Its cells' missing counts, after it went from wasDone to what it is
		void Count(State& state, const Placement& placement, bool wasDone)
		{
			bool done = Done(placement);
			if (done == wasDone)
				return;
			ForEachCell(placement, [&](CellKey key) {
				auto found = state.cells.find(key);
				if (found != state.cells.end())
					found->second.missing += done ? -1 : 1;
			});
		}

		void PlaceTracked(State& state, std::size_t index)
		{
			auto& placement = state.placements[index];
			if (Done(placement))
				return;
			if (placement.idleSince)
			{
				state.idleCost -= placement.cost;
				placement.idleSince.reset();
			}
			Place(state, placement);
			Count(state, placement, false);
		}

		void UnplaceTracked(State& state, std::size_t index)
		{
			auto& placement = state.placements[index];
			if (!placement.object)
				return;
			Unplace(state, placement);
			Count(state, placement, true);
			if (placement.owned && placement.make && placement.collide)
			{
				placement.idleSince = Clock::now();
				state.idle.push_back(index);
				state.idleCost += placement.cost;
			}
		}

		/// The collides of what was let go longest ago, while what was let go keeps more than IdleBudget
		void FreeIdle(State& state)
		{
			auto* collision = PhysicsInterfaces().collision;
			auto now = Clock::now();
			for (int freed = 0; state.idleCost > IdleBudget && !state.idle.empty() && freed < FreesPerFrame;)
			{
				auto& placement = state.placements[state.idle.front()];
				if (!placement.idleSince || placement.object)
				{
					state.idle.pop_front();
					continue;
				}
				if (now - *placement.idleSince < IdleAtLeast ||
					Virtual<IsCollisionModelUsedFn>(state.environment, KnownSlots()->isCollisionModelUsed)(state.environment, placement.collide))
					return;
				Virtual<void (*)(void*, void*)>(collision, PhysicsSlots().destroyCollide)(collision, placement.collide);
				placement.collide = nullptr;
				placement.built = false;
				placement.idleSince.reset();
				state.idleCost -= placement.cost;
				state.idle.pop_front();
				++freed;
			}
		}

		/// The players' cells and the awake objects', each once
		std::vector<CellKey> Centres(State& state, std::span<const math::Vector3d> players)
		{
			std::vector<CellKey> centres;
			auto add = [&](const math::Vector3d& at) {
				if (std::isfinite(at.x) && std::isfinite(at.y))
					centres.push_back({CellIndex(at.x), CellIndex(at.y)});
			};
			for (const auto& player : players)
				add(player);
			ActiveObjects(state.environment, state.active);
			auto* objects = DoublePhysicsObjects();
			for (auto* object : state.active)
				add(objects->GetPosition(static_cast<GamePhysicsObject*>(object)).position);
			std::ranges::sort(centres);
			auto [from, to] = std::ranges::unique(centres);
			centres.erase(from, to);
			return centres;
		}

		/// The cells to place and keep around centres: what comes into reach is queued, nearest last, and what goes out of
		/// keeping is let go
		void Reach(State& state, std::vector<CellKey> centres)
		{
			std::unordered_map<CellKey, int, CellHash> wanted;
			std::unordered_set<CellKey, CellHash> kept;
			for (const auto& centre : centres)
			{
				for (int dy = -KeepCells; dy <= KeepCells; ++dy)
				{
					for (int dx = -KeepCells; dx <= KeepCells; ++dx)
					{
						CellKey key{centre.x + dx, centre.y + dy};
						if (!state.cells.contains(key))
							continue;
						kept.insert(key);
						int distance = std::max(std::abs(dx), std::abs(dy));
						if (distance > ReachCells)
							continue;
						auto [at, added] = wanted.try_emplace(key, distance);
						if (!added)
							at->second = std::min(at->second, distance);
					}
				}
			}
			for (const auto& [key, distance] : wanted)
			{
				if (state.wanted.contains(key))
					continue;
				const auto& cell = state.cells.find(key)->second;
				if (!cell.missing)
					continue;
				for (auto index : cell.placements)
				{
					if (!Done(state.placements[index]))
						state.pending.push_back(index);
				}
			}
			auto leave = [&](const CellKey& key) {
				auto found = state.cells.find(key);
				if (found == state.cells.end())
					return;
				for (auto index : found->second.placements)
				{
					const auto& placement = state.placements[index];
					if (Releasable(placement) && !InAny(placement, kept))
						state.going.push_back(index);
				}
			};
			for (const auto& key : state.kept)
			{
				if (!kept.contains(key))
					leave(key);
			}
			for (const auto& key : state.forced)
			{
				if (!kept.contains(key))
					leave(key);
			}
			state.forced.clear();
			state.wanted = std::move(wanted);
			state.kept = std::move(kept);
			state.centres = std::move(centres);

			std::ranges::sort(state.pending);
			auto [from, to] = std::ranges::unique(state.pending);
			state.pending.erase(from, to);
			std::vector<std::pair<int, std::size_t>> queued;
			for (auto index : state.pending)
			{
				int nearest = std::numeric_limits<int>::max();
				ForEachCell(state.placements[index], [&](CellKey key) {
					if (auto found = state.wanted.find(key); found != state.wanted.end())
						nearest = std::min(nearest, found->second);
				});
				if (nearest != std::numeric_limits<int>::max() && !Done(state.placements[index]))
					queued.emplace_back(nearest, index);
			}
			std::ranges::sort(queued, std::greater{});
			state.pending.clear();
			for (const auto& [distance, index] : queued)
				state.pending.push_back(index);
		}

		/// A server's placements around its players and awake objects, a few a tick. The first time all at once
		void PlaceAroundActivity(State& state, std::span<const math::Vector3d> players)
		{
			bool first = !state.placed;
			state.placed = true;
			auto centres = Centres(state, players);
			if (first || centres != state.centres || !state.forced.empty())
				Reach(state, std::move(centres));
			auto started = Clock::now();
			int done = 0;
			auto inTime = [&] { return first || done == 0 || Clock::now() - started < ServerPlaceTime; };
			if (!state.going.empty())
			{
				// what touches them stays asleep, and nothing near is awake
				ActiveObjects(state.environment, state.active);
				auto before = state.active;
				std::ranges::sort(before);
				while (!state.going.empty() && inTime())
				{
					auto index = state.going.back();
					state.going.pop_back();
					const auto& placement = state.placements[index];
					if (Releasable(placement) && !InAny(placement, state.kept))
					{
						UnplaceTracked(state, index);
						++done;
					}
				}
				ActiveObjects(state.environment, state.active);
				for (auto* object : state.active)
				{
					if (!std::ranges::binary_search(before, object))
						Virtual<void (*)(void*)>(object, PhysicsSlots().sleep)(object);
				}
			}
			while (!state.pending.empty() && inTime())
			{
				auto index = state.pending.back();
				state.pending.pop_back();
				if (!Done(state.placements[index]) && InAny(state.placements[index], state.wanted))
				{
					PlaceTracked(state, index);
					++done;
				}
			}
			FreeIdle(state);
		}

		/// CPhysicsObject's IVP object, its core, and the core's radius and speed
		struct CoreLayout
		{
			std::ptrdiff_t objectIvp = 0;
			std::ptrdiff_t ivpCore = 0;
			std::ptrdiff_t radius = 0;
			std::ptrdiff_t speed = 0;
		};

		/// Null where this build's aren't known
		const CoreLayout* KnownCoreLayout()
		{
			static const std::optional<CoreLayout> known = []() -> std::optional<CoreLayout> {
				auto objectIvp = sites::PhysicsObjectIvp.Get();
				auto ivpCore = sites::IvpObjectCore.Get();
				auto radius = sites::IvpCoreRadius.Get();
				auto speed = sites::IvpCoreSpeed.Get();
				if (!objectIvp || !ivpCore || !radius || !speed)
				{
					Log::Warning("level physics: an awake object's size isn't known, what's made around it is {} wide", GuardReach * 2);
					return std::nullopt;
				}
				return CoreLayout{*objectIvp, *ivpCore, *radius, *speed};
			}();
			return known ? &*known : nullptr;
		}

		/// How far from its centre an object can reach by the end of a step this long
		double StepReach(const void* object, float seconds)
		{
			const auto* layout = KnownCoreLayout();
			if (!layout)
				return GuardReach;
			auto ivp = ReadAt<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(object) + layout->objectIvp);
			auto core = ivp ? ReadAt<std::uintptr_t>(ivp + layout->ivpCore) : 0;
			if (!core)
				return GuardReach;
			auto radius = ReadAt<float>(core + layout->radius);
			auto speed = ReadAt<math::Vector3f>(core + layout->speed);
			double metres = radius + math::Length(math::Vector3d(speed)) * std::max(seconds, 0.0f) * 2.0;
			double reach = metres * InchesPerMetre + GuardMargin;
			// a body gone NaN, or one bigger than a map: what it was before
			if (!std::isfinite(reach))
				return GuardReach;
			return std::min(reach, MaxGuardReach);
		}

		/// Before a server's step: what each awake object can reach in it is placed, at once where it isn't yet, so nothing
		/// moves where the map isn't. The rest of its cells comes with the others, nearest first
		void PlaceAroundAwake(State& state, float seconds)
		{
			auto* objects = DoublePhysicsObjects();
			ActiveObjects(state.environment, state.active);
			std::optional<Clock::time_point> started;
			int placed = 0;
			for (auto* object : state.active)
			{
				auto at = objects->GetPosition(static_cast<GamePhysicsObject*>(object)).position;
				if (!std::isfinite(at.x) || !std::isfinite(at.y))
					continue;
				double reach = StepReach(object, seconds);
				double low[2] = {at.x - reach, at.y - reach};
				double high[2] = {at.x + reach, at.y + reach};
				for (auto y = CellIndex(low[1]); y <= CellIndex(high[1]); ++y)
				{
					for (auto x = CellIndex(low[0]); x <= CellIndex(high[0]); ++x)
					{
						auto found = state.cells.find({x, y});
						if (found == state.cells.end() || !found->second.missing)
							continue;
						bool any = false;
						for (auto index : found->second.placements)
						{
							const auto& placement = state.placements[index];
							if (Done(placement) || placement.max[0] < low[0] || placement.min[0] > high[0] || placement.max[1] < low[1] ||
								placement.min[1] > high[1])
								continue;
							if (!started)
								started = Clock::now();
							PlaceTracked(state, index);
							++placed;
							any = true;
						}
						if (any)
							state.forced.push_back({x, y});
					}
				}
			}
			if (!started)
				return;
			auto took = std::chrono::duration<double, std::milli>(Clock::now() - *started).count();
			if (took >= 4.0)
				Log::Info("level physics: {} objects made at once around awake objects, in {:.1f} ms", placed, took);
		}

		using SimulateFn = void (*)(void* environment, float deltaTime);

		struct SimulateHook
		{
			std::optional<Detour> detour;
			SimulateFn original = nullptr;
			bool tried = false;
		};

		SimulateHook& Simulating()
		{
			static SimulateHook hook;
			return hook;
		}

		/// IPhysicsEnvironment::Simulate
		void SimulateDetour(void* environment, float deltaTime)
		{
			auto& state = Current(false);
			if (state.aroundActivity && environment == state.environment && state.level && state.level == level::CurrentLevel())
				PlaceAroundAwake(state, deltaTime);
			Simulating().original(environment, deltaTime);
		}

		bool HookSimulate(void* environment)
		{
			auto& hook = Simulating();
			if (hook.tried)
				return hook.detour.has_value();
			hook.tried = true;
			auto* function = (*static_cast<void* const* const*>(environment))[PhysicsSlots().simulate];
			// out of GMX's switch, as the server's environments come and go with its levels
			Detour::SwitchRole role(false);
			auto detour = Detour::Create(function, reinterpret_cast<void*>(&SimulateDetour));
			if (!detour)
			{
				Log::Warning("level physics: {}", detour.error());
				return false;
			}
			hook.original = detour->Original<SimulateFn>();
			if (auto enabled = detour->Enable(); !enabled)
			{
				Log::Warning("level physics: {}", enabled.error());
				return false;
			}
			hook.detour.emplace(std::move(*detour));
			return true;
		}

		void ForgetActivity(State& state)
		{
			state.aroundActivity = false;
			state.silent = nullptr;
			state.cells.clear();
			state.wanted.clear();
			state.kept.clear();
			state.centres.clear();
			state.going.clear();
			state.forced.clear();
			state.idle.clear();
			state.idleCost = 0;
		}

		/// A server places around its players and awake objects unless -gmx_all_collision, or where this build's vphysics
		/// isn't known well enough
		void StartAroundActivity(State& state)
		{
			ForgetActivity(state);
			if (platform::HasLaunchOption(AllCollisionOption) || !DoublePhysicsObjects())
				return;
			state.silent = FindSilentFlag(state.environment);
			if (!state.silent || !HookSimulate(state.environment))
			{
				state.silent = nullptr;
				return;
			}
			IndexCells(state);
			state.aroundActivity = true;
			Log::Info("map {}: its objects are made around players and awake objects, in {} cells", state.level->name, state.cells.size());
		}
	}

	namespace
	{
		/// Whether an environment is still one of vphysics' own
		bool Active(void* physics, void* environment)
		{
			for (int i = 0;; ++i)
			{
				auto* active = Virtual<GetEnvironmentFn>(physics, PhysicsSlots().getActiveEnvironmentByIndex)(physics, i);
				if (!active)
					return false;
				if (active == environment)
					return true;
			}
		}
	}

	void SetClientEnvironment(void* const* global)
	{
		clientEnvironmentGlobal = global;
	}

	void UpdateLevelPhysics(bool client, const std::optional<math::Vector3d>& player, std::span<const math::Vector3d> players)
	{
		auto& state = Current(client);
		const auto& interfaces = PhysicsInterfaces();
		const auto* known = KnownSlots();
		if (!interfaces.physics || !known)
			return;
		const auto& slots = *known;
		auto* global = clientEnvironmentGlobal.load();
		auto* clientEnvironment = global ? *global : nullptr;
		void* environment = nullptr;
		if (client)
			environment = clientEnvironment;
		else
		{
			// the first that isn't the client's
			for (int i = 0;; ++i)
			{
				auto* active = Virtual<GetEnvironmentFn>(interfaces.physics, PhysicsSlots().getActiveEnvironmentByIndex)(interfaces.physics, i);
				if (!active || active != clientEnvironment)
				{
					environment = active;
					break;
				}
			}
		}
		if (environment != state.environment)
		{
			ForgetActivity(state);
			// a gone environment took its objects with it, not the collides they were made from
			if (state.environment && !Active(interfaces.physics, state.environment))
			{
				auto destroy = [&](void* collide) { Virtual<void (*)(void*, void*)>(interfaces.collision, PhysicsSlots().destroyCollide)(interfaces.collision, collide); };
				for (const auto& placement : state.placements)
				{
					if (placement.owned && placement.collide)
						destroy(placement.collide);
				}
				for (const auto& retired : state.retired)
				{
					if (retired.owned && retired.collide)
						destroy(retired.collide);
				}
			}
			state.placements.clear();
			state.placed = false;
			state.pending.clear();
			state.retired.clear();
			state.level.reset();
			state.worldEntity = nullptr;
			state.environment = environment;
			if (client)
				TrackClientEnvironment(environment);
		}
		if (!environment)
			return;
		auto* collision = interfaces.collision;
		// with the delete queue on (the server's), a destroyed object stays in the world until the queue is cleaned up
		std::erase_if(state.retired, [&](const Retired& retired) {
			if (Virtual<IsCollisionModelUsedFn>(environment, slots.isCollisionModelUsed)(environment, retired.collide))
				return false;
			if (retired.owned)
				Virtual<void (*)(void*, void*)>(collision, PhysicsSlots().destroyCollide)(collision, retired.collide);
			return true;
		});

		auto level = level::CurrentLevel();
		if (level == state.level)
		{
			if (level && state.aroundActivity)
				PlaceAroundActivity(state, players);
			else if (level)
				PlaceInReach(state, player);
			return;
		}
		for (auto& placement : state.placements)
		{
			Unplace(state, placement);
			if (placement.collide)
				state.retired.push_back({placement.collide, placement.owned, placement.owned ? nullptr : state.shapes});
		}
		ForgetActivity(state);
		state.placements.clear();
		state.placed = false;
		state.pending.clear();
		state.level.reset();
		state.shapes.reset();
		if (!level)
			return;
		if (!state.worldEntity)
		{
			int count = 0;
			auto* const* objects = Virtual<GetObjectListFn>(environment, PhysicsSlots().getObjectList)(environment, &count);
			state.worldEntity = FindWorldEntity(objects, count);
			if (!state.worldEntity)
				return;
		}
		state.level = level;
		state.shapes = LevelInstanceShapes();
		// what the environment has before the map's are made
		if (client)
			TrackClientEnvironment(environment);
		Make(state, *level);
		if (!client)
			StartAroundActivity(state);
		if (state.aroundActivity)
			PlaceAroundActivity(state, players);
		else
			PlaceInReach(state, player);
	}

	void UpdateLevelPhysics(std::span<const math::Vector3d> players)
	{
		UpdateLevelPhysics(false, std::nullopt, players);
	}

	void UpdateClientLevelPhysics(const std::optional<math::Vector3d>& player)
	{
		UpdateLevelPhysics(true, player, {});
	}

	InstanceShapes::~InstanceShapes()
	{
		auto* collision = PhysicsInterfaces().collision;
		const auto* slots = KnownSlots();
		for (auto& model : models_)
		{
			if (model.collide && collision && slots)
				Virtual<void (*)(void*, void*)>(collision, slots->vcollideUnload)(collision, model.vcollide);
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
		const auto* known = KnownSlots();
		if (!interfaces.collision || !interfaces.surfaceProps || !known)
			return nullptr;
		const auto& slots = *known;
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
			Virtual<void (*)(void*, void*, int, const char*, int, bool)>(interfaces.collision, slots.vcollideLoad)(interfaces.collision,
				model.vcollide, solidCount, reinterpret_cast<const char*>(bytes->data() + headerSize),
				static_cast<int>(bytes->size() - static_cast<std::size_t>(headerSize)), false);
			void** solids = nullptr;
			std::memcpy(&solids, model.vcollide + slots.collideSolids, sizeof(solids));
			std::uint16_t count = 0;
			std::memcpy(&count, model.vcollide, sizeof(count));
			if (!solids || (count & 0x7fff) == 0)
				continue;
			model.collide = solids[0];
			// the solid's surfaceprop, as the model's $surfaceprop names it
			const char* keys = nullptr;
			std::memcpy(&keys, model.vcollide + slots.collideKeyValues, sizeof(keys));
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
			model.surface = std::max(0, Virtual<GetSurfaceIndexFn>(interfaces.surfaceProps, PhysicsSlots().getSurfaceIndex)(interfaces.surfaceProps,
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
		const auto* slots = KnownSlots();
		if (!collision || !collide || !slots)
			return;
		Vector3f origin{0.0f, 0.0f, 0.0f};
		Vector3f turned{angles.x, angles.y, angles.z};
		Virtual<void (*)(void*, const std::byte*, const void*, const Vector3f*, const Vector3f*, std::byte*)>(collision, slots->traceBox)(
			collision, ray, collide, &origin, &turned, trace);
	}
}
