#include "gmx/vphysics/island_physics.h"

#include "gmx/engine/chunk_streaming.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/island_collision.h"
#include "gmx/log.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/static_objects.h"
#include "gmx/vphysics/vphysics_patch.h"
#include "gmx/world/island_generators.h"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		// vcollide_t: solid count (15 bits), solids, key values
		constexpr std::ptrdiff_t CollideSolids = 0x8;
		constexpr std::ptrdiff_t CollideKeyValues = 0x10;
		// IVPhysicsKeyParser
		constexpr int BlockNameSlot = 1;
		constexpr int FinishedSlot = 2;
		constexpr int ParseSolidSlot = 3;
		constexpr int ParseFluidSlot = 4;
		constexpr int SkipBlockSlot = 9;
		/// solid_t starts with its index; the rest is room for its names, mass centre and objectparams_t
		constexpr std::size_t SolidSize = 0x1000;
		/// fluid_t: index, surfaceprop[512], then fluidparams_t (surface plane, current velocity, ...) 8-byte aligned
		constexpr std::size_t FluidSize = 0x400;
		constexpr std::ptrdiff_t FluidSurfaceProp = 4;
		constexpr std::ptrdiff_t FluidPlane = 0x208;
		constexpr std::ptrdiff_t FluidCurrent = 0x218;

		using KeyParserCreateFn = void* (*)(void* collision, const char* keyValues);
		using KeyParserDestroyFn = void (*)(void* collision, void* parser);
		using BlockNameFn = const char* (*)(void* parser);
		using FinishedFn = bool (*)(void* parser);
		using ParseFn = void (*)(void* parser, void* block, void* handler);
		using SkipBlockFn = void (*)(void* parser);
		using GetCallbackFlagsFn = unsigned short (*)(void* object);
		using SetCallbackFlagsFn = void (*)(void* object, unsigned short flags);
		using SetContentsFn = void (*)(void* object, unsigned int contents);
		using CreateFluidControllerFn = void* (*)(void* environment, void* object, void* params);
		using DestroyFluidControllerFn = void (*)(void* environment, void* controller);

		/// IVPhysicsKeyHandler: what the parser hands keys it doesn't know. A solid's contents is one
		class SolidKeys
		{
		public:
			virtual void ParseKeyValue(void*, const char* key, const char* value)
			{
				if (std::string_view(key) == "contents")
					contents = static_cast<unsigned int>(std::strtoul(value, nullptr, 10));
			}

			virtual void SetDefaults(void*) { contents = 0; }

			unsigned int contents = 0;
		};

		struct Bodies
		{
			/// Keeps the island's collision, which the objects are made from
			std::shared_ptr<const world::CollisionPiece> piece;
			std::vector<void*> objects;
			std::vector<void*> fluids;
		};

		struct State
		{
			void* environment = nullptr;
			void* worldEntity = nullptr;
			std::map<const world::CollisionPiece*, Bodies> bodies;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		template <class T>
		T Get(const std::byte* base, std::ptrdiff_t offset)
		{
			T value;
			std::memcpy(&value, base + offset, sizeof(T));
			return value;
		}

		void Destroy(void* environment, Bodies& bodies)
		{
			for (auto* fluid : bodies.fluids)
				Virtual<DestroyFluidControllerFn>(environment, DestroyFluidControllerSlot)(environment, fluid);
			for (auto* object : bodies.objects)
				Virtual<DestroyObjectFn>(environment, DestroyObjectSlot)(environment, object);
			bodies.fluids.clear();
			bodies.objects.clear();
		}

		Bodies Make(const State& state, const std::shared_ptr<const world::CollisionPiece>& piece, const engine::IslandPiece& island)
		{
			Bodies bodies{piece, {}, {}};
			const auto* collide = island.Collision().WorldCollide();
			if (!collide)
				return bodies;
			auto solidCount = Get<std::uint16_t>(collide, 0) & 0x7fff;
			auto* const* solids = Get<void* const*>(collide, CollideSolids);
			const auto* keyValues = Get<const char*>(collide, CollideKeyValues);
			if (solidCount < 1 || !solids || !keyValues)
				return bodies;

			const auto& interfaces = PhysicsInterfaces();
			auto* environment = state.environment;
			// a client's physics is in its frame, and moves with it
			auto origin = island.Origin() - engine::ClientFrame().value_or(math::Vector3d{});
			Vector3f position{static_cast<float>(origin.x), static_cast<float>(origin.y), static_cast<float>(origin.z)};
			Vector3f angles{0.0f, 90.0f * static_cast<float>(island.QuarterTurns()), 0.0f};
			auto surface = [&](const char* name) {
				return Virtual<GetSurfaceIndexFn>(interfaces.surfaceProps, GetSurfaceIndexSlot)(interfaces.surfaceProps, name);
			};
			int world = surface("default");

			auto make = [&](int index, int material, const char* name) -> void* {
				if (index < 0 || index >= solidCount || !solids[index])
					return nullptr;
				ObjectParams params;
				params.name = name;
				params.gameData = state.worldEntity;
				auto* object = Virtual<CreatePolyObjectFn>(environment, CreatePolyObjectStaticSlot)(environment, solids[index], material,
					&position, &angles, &params);
				if (!object)
					return nullptr;
				auto flags = Virtual<GetCallbackFlagsFn>(object, GetCallbackFlagsSlot)(object);
				Virtual<SetCallbackFlagsFn>(object, SetCallbackFlagsSlot)(object, static_cast<unsigned short>(flags | FluidTouchCallback));
				// made through float metres: far out it goes where the double says
				if (DoublePhysicsObjects() && IsFar(origin))
					DoublePhysicsObjects()->SetPosition(static_cast<GamePhysicsObject*>(object), origin,
						{0.0f, angles.y, 0.0f}, true);
				bodies.objects.push_back(object);
				return object;
			};

			make(0, world, "gmx island");
			auto* parser = Virtual<KeyParserCreateFn>(interfaces.collision, KeyParserCreateSlot)(interfaces.collision, keyValues);
			if (!parser)
				return bodies;
			while (!Virtual<FinishedFn>(parser, FinishedSlot)(parser))
			{
				std::string_view block = Virtual<BlockNameFn>(parser, BlockNameSlot)(parser);
				if (block == "solid" || block == "staticsolid")
				{
					alignas(16) std::byte solid[SolidSize]{};
					SolidKeys keys;
					Virtual<ParseFn>(parser, ParseSolidSlot)(parser, solid, &keys);
					auto index = Get<int>(solid, 0);
					// the first is the world's, made already
					if (index == 0)
						continue;
					if (auto* object = make(index, world, "gmx island"))
						Virtual<SetContentsFn>(object, SetContentsSlot)(object, keys.contents);
				}
				else if (block == "fluid")
				{
					alignas(16) std::byte fluid[FluidSize]{};
					Virtual<ParseFn>(parser, ParseFluidSlot)(parser, fluid, nullptr);
					auto index = Get<int>(fluid, 0);
					auto* object = index > 0 ? make(index, surface(reinterpret_cast<const char*>(fluid + FluidSurfaceProp)), "gmx island fluid")
											 : nullptr;
					if (!object)
						continue;
					// the controller takes its plane in world space, as the object is now
					float plane[4];
					float current[3];
					std::memcpy(plane, fluid + FluidPlane, sizeof(plane));
					std::memcpy(current, fluid + FluidCurrent, sizeof(current));
					auto turns = island.QuarterTurns();
					auto normal = world::QuarterTurned({plane[0], plane[1], plane[2]}, turns);
					auto velocity = world::QuarterTurned({current[0], current[1], current[2]}, turns);
					float worldPlane[4] = {static_cast<float>(normal.x), static_cast<float>(normal.y), static_cast<float>(normal.z),
						static_cast<float>(plane[3] + math::Dot(normal, origin))};
					float worldCurrent[3] = {static_cast<float>(velocity.x), static_cast<float>(velocity.y), static_cast<float>(velocity.z)};
					std::memcpy(fluid + FluidPlane, worldPlane, sizeof(worldPlane));
					std::memcpy(fluid + FluidCurrent, worldCurrent, sizeof(worldCurrent));
					if (auto* controller = Virtual<CreateFluidControllerFn>(environment, CreateFluidControllerSlot)(environment, object,
							fluid + FluidPlane))
						bodies.fluids.push_back(controller);
				}
				else
					Virtual<SkipBlockFn>(parser, SkipBlockSlot)(parser);
			}
			Virtual<KeyParserDestroyFn>(interfaces.collision, KeyParserDestroySlot)(interfaces.collision, parser);
			return bodies;
		}
	}

	void UpdateIslandPhysics()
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
			state.worldEntity = nullptr;
			state.environment = environment;
		}
		if (!environment)
			return;

		auto chunks = engine::LoadedChunks();
		std::map<const world::CollisionPiece*, std::shared_ptr<const world::CollisionPiece>> wanted;
		if (chunks)
		{
			for (const auto& piece : chunks->pieces)
			{
				if (dynamic_cast<const engine::IslandPiece*>(piece.get()))
					wanted.emplace(piece.get(), piece);
			}
		}
		for (auto it = state.bodies.begin(); it != state.bodies.end();)
		{
			if (wanted.contains(it->first))
			{
				++it;
				continue;
			}
			Destroy(environment, it->second);
			it = state.bodies.erase(it);
		}
		if (wanted.size() == state.bodies.size())
			return;

		if (!state.worldEntity)
		{
			int count = 0;
			auto* const* objects = Virtual<GetObjectListFn>(environment, GetObjectListSlot)(environment, &count);
			state.worldEntity = FindWorldEntity(objects, count);
			if (!state.worldEntity)
				return;
		}
		for (const auto& [key, piece] : wanted)
		{
			if (state.bodies.contains(key))
				continue;
			const auto& island = static_cast<const engine::IslandPiece&>(*piece);
			auto bodies = Make(state, piece, island);
			Log::Info("island {}: {} static objects and {} fluids at {} {} {}", island.Collision().Map(), bodies.objects.size(),
				bodies.fluids.size(), island.Origin().x, island.Origin().y, island.Origin().z);
			state.bodies.emplace(key, std::move(bodies));
		}
	}
}
