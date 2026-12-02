#include "gmx/client/model_lighting_patch.h"

#include "gmx/client/bsp_insert_renderer.h"
#include "gmx/engine/chunk_streaming.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/bsp_insert_collision.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/partition/spatial_grid.h"
#include "gmx/world/bsp_insert_generators.h"
#include "gmx/world/model_lighting.h"
#include "gmx/world/sky_light.h"
#include "gmx/world/world.h"

#include <atomic>
#include <cstring>
#include <deque>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace gmx::client
{
	namespace
	{
		// in 2026.09.17
		constexpr const char* ComputeStaticPattern =
			"48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 83 EC 30 65 48 8B 04 25 58 00 00 00 48 8B E9 44 8B 15 ?? ?? ?? ?? 41 0F B6";
		constexpr const char* AddWorldLightPattern =
			"48 89 5C 24 20 48 89 54 24 10 55 56 41 54 41 55 41 57 48 8D 6C 24 F1 48 81 EC A0 00 00 00 44 8B 69 28 4D 8B F9 49 8B F0";
		// R_StudioInitLightingCache (0x1801e33c0): clears the 0x4de968 bytes of entries
		constexpr const char* InitCachePattern = "48 8D 35 ?? ?? ?? ?? 33 D2 48 8B CE 41 B8 68 E9 4D 00";
		constexpr std::size_t InitCacheStart = 0xf;
		// AddStaticLighting (0x1801dcf22): mov rax, [host_state.worldbrush]; xor r14d, r14d; cmp [rax+0x128], r14d
		constexpr const char* WorldBrushPattern = "48 8B 05 ?? ?? ?? ?? 45 33 F6 44 39 B0 28 01 00 00";

		// worldbrushdata_t
		constexpr std::ptrdiff_t WorldLightCount = 0x128;
		constexpr std::ptrdiff_t WorldLights = 0x130;

		// CBaseLightCache: LightingStateInfo_t, then the static LightingState_t (r_boxcolor[6], numlights, locallight[4])
		constexpr std::ptrdiff_t CacheHasSkylight = 0x10;
		constexpr std::ptrdiff_t CacheStaticState = 0x18;
		constexpr std::ptrdiff_t StateLightCount = 0x48;
		constexpr std::ptrdiff_t CacheLightingFlags = 0x1e8;
		constexpr std::ptrdiff_t CacheLightStyles = 0x1f0;
		constexpr std::size_t LightStyleBytes = 16;
		/// HACKLIGHTCACHEFLAGS_HASSWITCHABLELIGHTSTYLE | HACKLIGHTCACHEFLAGS_HASNONSWITCHABLELIGHTSTYLE
		constexpr std::uint32_t LightStyleFlags = 0x3;

		/// dworldlight_t as the engine keeps it, version 0
		struct EngineLight
		{
			float origin[3];
			float intensity[3];
			float normal[3];
			std::int32_t cluster;
			std::int32_t type;
			std::int32_t style;
			float stopdot;
			float stopdot2;
			float exponent;
			float radius;
			float constantAttn;
			float linearAttn;
			float quadraticAttn;
			std::int32_t flags;
			std::int32_t texinfo;
			std::int32_t owner;
		};
		static_assert(sizeof(EngineLight) == 0x58);

		using ComputeStaticFn = const std::byte* (*)(std::byte* cache, const float* origin, int leaf, bool staticProp);
		using AddWorldLightFn = const std::byte* (*)(void* light, void* zBuffer, std::byte* state, std::byte* info, const float* origin,
			const std::byte* vis, bool dynamic, bool ignoreVis, bool ignoreVisTest);
		using InitCacheFn = void (*)();

		struct Placement
		{
			partition::Bounds bounds;
			math::Vector3d origin;
			int turns = 0;
			std::shared_ptr<const world::ModelLighting> lighting;
			std::vector<EngineLight> lights;
		};

		struct Snapshot
		{
			math::Vector3d frame;
			std::vector<Placement> placements;
			/// On the world's own ground
			std::optional<world::LightCube> open;
		};

		/// What grass reflects, near enough for any ground
		constexpr double GroundReflectivity = 0.25;

		/// A replaced snapshot's lights stay alive this many updates: lighting states copied out of the cache point at them
		constexpr int RetiredUpdates = 8;

		struct State
		{
			std::optional<Detour> detour;
			ComputeStaticFn original = nullptr;
			AddWorldLightFn addWorldLight = nullptr;
			InitCacheFn initCache = nullptr;
			std::uintptr_t worldBrush = 0;
			std::atomic<std::shared_ptr<const Snapshot>> snapshot;

			// main thread
			std::vector<std::pair<const void*, const void*>> key;
			/// The chunks and the BSP-inserts' lighting version key was made from
			std::shared_ptr<const world::ChunkSnapshot> keyChunks;
			std::uint64_t keyVersion = 0;
			std::optional<math::Vector3d> frame;
			std::optional<world::SkyLight> sky;
			std::deque<std::pair<std::shared_ptr<const Snapshot>, int>> retired;
			/// The engine's own sun and sky lights as the map had them, while gmx.sky's are written over them, and that map
			std::vector<std::pair<EngineLight*, EngineLight>> replaced;
			std::shared_ptr<const world::World> replacedIn;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		/// The main map's sun: the world's
		EngineLight* WorldSun(const State& state)
		{
			auto* worldBrush = ReadAt<std::byte*>(state.worldBrush);
			if (!worldBrush)
				return nullptr;
			int count = ReadAt<std::int32_t>(reinterpret_cast<std::uintptr_t>(worldBrush + WorldLightCount));
			auto* lights = ReadAt<EngineLight*>(reinterpret_cast<std::uintptr_t>(worldBrush + WorldLights));
			for (int i = 0; lights && i < count; ++i)
			{
				if (lights[i].type == world::EmitSkylight)
					return &lights[i];
			}
			return nullptr;
		}

		/// gmx.sky's sun and sky written over the engine's own lights, or the map's put back
		void SetEngineSky(State& state, const std::optional<world::SkyLight>& sky, bool overridden)
		{
			auto* worldBrush = ReadAt<std::byte*>(state.worldBrush);
			auto* lights = worldBrush ? ReadAt<EngineLight*>(reinterpret_cast<std::uintptr_t>(worldBrush + WorldLights)) : nullptr;
			int count = worldBrush ? ReadAt<std::int32_t>(reinterpret_cast<std::uintptr_t>(worldBrush + WorldLightCount)) : 0;
			// a new map has its own lights
			auto world = world::CurrentWorld();
			if (state.replacedIn == world)
			{
				for (auto& [light, original] : state.replaced)
					*light = original;
			}
			state.replaced.clear();
			state.replacedIn = world;
			if (!overridden || !sky || !lights)
				return;
			for (int i = 0; i < count; ++i)
			{
				auto& light = lights[i];
				if (light.type != world::EmitSkylight && light.type != world::EmitSkyAmbient)
					continue;
				state.replaced.emplace_back(&light, light);
				// the lights hold a luxel's linear value, the sky 255 times that
				const auto& colour = light.type == world::EmitSkylight ? sky->sun : sky->ambient;
				light.intensity[0] = static_cast<float>(colour.x / 255.0);
				light.intensity[1] = static_cast<float>(colour.y / 255.0);
				light.intensity[2] = static_cast<float>(colour.z / 255.0);
				if (light.type == world::EmitSkylight)
				{
					light.normal[0] = static_cast<float>(sky->direction.x);
					light.normal[1] = static_cast<float>(sky->direction.y);
					light.normal[2] = static_cast<float>(sky->direction.z);
				}
			}
		}

		EngineLight Placed(const world::ModelLight& light, const math::Vector3d& origin, int turns, const math::Vector3d& frame)
		{
			auto at = world::QuarterTurned(light.origin, turns) + origin - frame;
			auto normal = world::QuarterTurned(math::Vector3d{light.normal.x, light.normal.y, light.normal.z}, turns);
			return EngineLight{
				.origin = {static_cast<float>(at.x), static_cast<float>(at.y), static_cast<float>(at.z)},
				.intensity = {light.intensity.x, light.intensity.y, light.intensity.z},
				.normal = {static_cast<float>(normal.x), static_cast<float>(normal.y), static_cast<float>(normal.z)},
				.cluster = light.cluster,
				.type = light.type,
				.style = light.style,
				.stopdot = light.stopdot,
				.stopdot2 = light.stopdot2,
				.exponent = light.exponent,
				.radius = light.radius,
				.constantAttn = light.constantAttn,
				.linearAttn = light.linearAttn,
				.quadraticAttn = light.quadraticAttn,
				.flags = light.flags,
				.texinfo = light.texinfo,
				.owner = 0,
			};
		}

		const std::byte* ComputeStaticHook(std::byte* cache, const float* origin, int leaf, bool staticProp)
		{
			auto& state = Current();
			const auto* vis = state.original(cache, origin, leaf, staticProp);
			auto snapshot = state.snapshot.load();
			if (!snapshot || (snapshot->placements.empty() && !snapshot->open))
				return vis;
			auto at = math::Vector3d{origin[0], origin[1], origin[2]} + snapshot->frame;
			const Placement* placement = nullptr;
			for (const auto& p : snapshot->placements)
			{
				if (partition::Contains(p.bounds, at))
				{
					placement = &p;
					break;
				}
			}
			if (!placement && !snapshot->open)
				return vis;

			world::LightCube turned;
			bool ambient = true;
			int bspInsertLeaf = -1;
			if (placement)
			{
				auto local = world::QuarterTurned(at - placement->origin, -placement->turns);
				bspInsertLeaf = placement->lighting->LeafAt(local);
				world::LightCube cube;
				ambient = placement->lighting->AmbientAt(bspInsertLeaf, local, cube);
				turned = world::QuarterTurned(cube, placement->turns);
			}
			else
				turned = *snapshot->open;
			auto* lightingState = cache + CacheStaticState;
			static_assert(sizeof(turned.faces) == StateLightCount);
			std::memcpy(lightingState, turned.faces.data(), sizeof(turned.faces));
			std::int32_t none = 0;
			std::memcpy(lightingState + StateLightCount, &none, sizeof(none));
			cache[CacheHasSkylight] = std::byte{0};
			if (!staticProp)
			{
				std::uint32_t flags;
				std::memcpy(&flags, cache + CacheLightingFlags, sizeof(flags));
				flags &= ~LightStyleFlags;
				std::memcpy(cache + CacheLightingFlags, &flags, sizeof(flags));
				std::memset(cache + CacheLightStyles, 0, LightStyleBytes);
			}

			// the BSP-insert's own lights, but its sun: the world's is used
			int cluster = placement ? placement->lighting->ClusterOf(bspInsertLeaf) : -1;
			for (std::size_t i = 0; placement && i < placement->lights.size(); ++i)
			{
				const auto& lighting = *placement->lighting;
				const auto& lights = lighting.Lights();
				const auto& light = lights[i];
				if (light.type == world::EmitSkylight || light.type == world::EmitSkyAmbient || light.style != 0)
					continue;
				if (ambient && (light.flags & world::LightInAmbientCube))
					continue;
				if (!lighting.ClusterSees(cluster, light.cluster))
					continue;
				state.addWorldLight(const_cast<EngineLight*>(&placement->lights[i]), nullptr, lightingState, cache, origin, vis, false,
					true, false);
			}
			if (auto* sun = WorldSun(state))
				state.addWorldLight(sun, nullptr, lightingState, cache, origin, vis, false, true, false);
			return vis;
		}

		std::expected<std::size_t, std::string> Find(const ModuleImage& image, const char* pattern)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(signature.error());
			return signature->FindUnique(image.code);
		}
	}

	std::expected<void, std::string> ModelLightingPatch::Apply(const ModuleImage& image)
	{
		auto& state = Current();
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
		auto computeStatic = Find(image, ComputeStaticPattern);
		if (!computeStatic)
			return std::unexpected("ComputeStaticLightingForCacheEntry: " + computeStatic.error());
		auto addWorldLight = Find(image, AddWorldLightPattern);
		if (!addWorldLight)
			return std::unexpected("AddWorldLightToLightingState: " + addWorldLight.error());
		auto initCache = Find(image, InitCachePattern);
		if (!initCache)
			return std::unexpected("R_StudioInitLightingCache: " + initCache.error());
		auto worldBrush = Find(image, WorldBrushPattern);
		if (!worldBrush)
			return std::unexpected("host_state.worldbrush: " + worldBrush.error());

		state.addWorldLight = reinterpret_cast<AddWorldLightFn>(code + *addWorldLight);
		state.initCache = reinterpret_cast<InitCacheFn>(code + *initCache - InitCacheStart);
		state.worldBrush = RelativeTarget(code + *worldBrush + 3);
		auto detour = Detour::Create(reinterpret_cast<void*>(code + *computeStatic), reinterpret_cast<void*>(&ComputeStaticHook));
		if (!detour)
			return std::unexpected(detour.error());
		state.original = detour->Original<ComputeStaticFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour = std::move(*detour);
		return {};
	}

	void UpdateModelLighting()
	{
		auto& state = Current();
		if (!state.detour)
			return;
		for (auto& [snapshot, updates] : state.retired)
			--updates;
		while (!state.retired.empty() && state.retired.front().second <= 0)
			state.retired.pop_front();

		auto chunks = engine::LoadedChunks();
		auto frame = engine::ClientFrame().value_or(math::Vector3d{});
		auto sky = WorldSky();
		auto sameSky = [](const std::optional<world::SkyLight>& a, const std::optional<world::SkyLight>& b) {
			return a.has_value() == b.has_value() && (!a || (a->sun == b->sun && a->ambient == b->ambient && a->direction == b->direction));
		};
		auto version = BspInsertLightingVersion();
		// nothing that goes into the key changed
		if (state.keyChunks && chunks == state.keyChunks && version == state.keyVersion && state.frame == frame && sameSky(sky, state.sky))
			return;
		state.keyChunks = chunks;
		state.keyVersion = version;
		std::vector<std::pair<const engine::BspInsertPiece*, std::shared_ptr<const world::ModelLighting>>> bspInserts;
		std::vector<std::pair<const void*, const void*>> key;
		if (chunks)
		{
			for (const auto& piece : chunks->pieces)
			{
				const auto* bspInsert = dynamic_cast<const engine::BspInsertPiece*>(piece.get());
				if (!bspInsert)
					continue;
				auto lighting = BspInsertModelLighting(bspInsert->Collision().Map());
				if (!lighting)
					continue;
				key.emplace_back(bspInsert, lighting.get());
				bspInserts.emplace_back(bspInsert, std::move(lighting));
			}
		}
		if (key == state.key && state.frame == frame && sameSky(sky, state.sky))
			return;
		if (!sameSky(sky, state.sky))
			SetEngineSky(state, sky, SkyOverridden());

		auto snapshot = std::make_shared<Snapshot>();
		snapshot->frame = frame;
		if (auto world = world::CurrentWorld(); world && sky)
		{
			auto faces = world::OpenGroundAmbient(*sky, GroundReflectivity);
			world::LightCube cube;
			for (std::size_t i = 0; i < 6; ++i)
				cube.faces[i] = {static_cast<float>(faces[i].x), static_cast<float>(faces[i].y), static_cast<float>(faces[i].z)};
			snapshot->open = cube;
		}
		for (auto& [bspInsert, lighting] : bspInserts)
		{
			Placement placement{bspInsert->Bounds(), bspInsert->Origin(), bspInsert->QuarterTurns(), lighting, {}};
			placement.lights.reserve(lighting->Lights().size());
			for (const auto& light : lighting->Lights())
				placement.lights.push_back(Placed(light, bspInsert->Origin(), bspInsert->QuarterTurns(), frame));
			snapshot->placements.push_back(std::move(placement));
		}
		if (auto old = state.snapshot.exchange(std::move(snapshot)))
			state.retired.emplace_back(std::move(old), RetiredUpdates);
		state.key = std::move(key);
		state.frame = frame;
		state.sky = sky;
		// its entries are keyed by frame-relative position, and hold the old lights
		state.initCache();
	}
}
