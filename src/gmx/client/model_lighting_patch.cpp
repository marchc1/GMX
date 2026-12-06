#include "gmx/client/model_lighting_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/engine/trace_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/level/level.h"
#include "gmx/memory/signature.h"
#include "gmx/world/model_lighting.h"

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

		struct Snapshot
		{
			math::Vector3d frame;
			/// A GMX map with baked light, and its world lights as the engine's, in the frame
			std::shared_ptr<const level::Level> level;
			std::vector<EngineLight> lights;
		};

		/// A replaced snapshot's lights stay alive this many updates: lighting states copied out of the cache point at them
		constexpr int RetiredUpdates = 8;

		struct State
		{
			std::optional<Detour> detour;
			std::optional<Detour> addWorldLightDetour;
			ComputeStaticFn original = nullptr;
			AddWorldLightFn addWorldLight = nullptr;
			InitCacheFn initCache = nullptr;
			std::atomic<std::shared_ptr<const Snapshot>> snapshot;

			// main thread
			bool keyed = false;
			std::optional<math::Vector3d> frame;
			std::shared_ptr<const level::Level> keyLevel;
			std::deque<std::pair<std::shared_ptr<const Snapshot>, int>> retired;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		EngineLight Placed(const gmxmap::WorldLight& light, const math::Vector3d& frame)
		{
			EngineLight out{};
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				out.origin[axis] = static_cast<float>(light.origin[axis] - frame[axis]);
				out.intensity[axis] = light.intensity[axis];
				out.normal[axis] = light.normal[axis];
			}
			out.cluster = -1;
			out.type = light.type;
			out.style = light.style;
			out.stopdot = light.stopdot;
			out.stopdot2 = light.stopdot2;
			out.exponent = light.exponent;
			out.radius = light.radius;
			out.constantAttn = light.constantAttn;
			out.linearAttn = light.linearAttn;
			out.quadraticAttn = light.quadraticAttn;
			out.flags = static_cast<std::int32_t>(light.flags);
			return out;
		}

		/// Sets the cache entry's static lighting state to just the cube, light styles off, and gives the state
		std::byte* SetAmbient(std::byte* cache, const level::Level::Cube& cube, bool staticProp)
		{
			auto* lightingState = cache + CacheStaticState;
			static_assert(sizeof(cube) == StateLightCount);
			std::memcpy(lightingState, cube.data(), sizeof(cube));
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
			return lightingState;
		}

		/// A model on a GMX map with baked light: the ambient samples around it, then the world lights without a light
		/// style whose radius reaches it, and the sun, the engine choosing the brightest and checking each gets there
		const std::byte* LightOnLevel(State& state, const Snapshot& snapshot, std::byte* cache, const float* origin, const std::byte* vis,
			bool staticProp)
		{
			auto at = math::Vector3d{origin[0], origin[1], origin[2]} + snapshot.frame;
			auto cube = snapshot.level->AmbientAt(at);
			if (!cube)
				return vis;
			auto* lightingState = SetAmbient(cache, *cube, staticProp);
			for (const auto& light : snapshot.lights)
			{
				if (light.type == world::EmitSkyAmbient)
					continue;
				if (light.type == world::EmitSkylight)
				{
					// the engine's own original, past AddWorldLightHook
					engine::SkyOnMiss sky;
					state.addWorldLight(const_cast<EngineLight*>(&light), nullptr, lightingState, cache, origin, vis, false, true, false);
					continue;
				}
				if (light.style != 0)
					continue;
				float dx = light.origin[0] - origin[0], dy = light.origin[1] - origin[1], dz = light.origin[2] - origin[2];
				if (light.radius > 0.0f && dx * dx + dy * dy + dz * dz > light.radius * light.radius)
					continue;
				state.addWorldLight(const_cast<EngineLight*>(&light), nullptr, lightingState, cache, origin, vis, false, true, false);
			}
			return vis;
		}

		/// On a GMX map, in the static lighting and the dynamic lighting the engine works out again each frame for a moving
		/// model: the sun's test for the sky past a model finds it where nothing's in the way, and no light is held to the
		/// stub's PVS, which says nothing about where the map's lamps are
		const std::byte* AddWorldLightHook(void* light, void* zBuffer, std::byte* lightingState, std::byte* info, const float* origin,
			const std::byte* vis, bool dynamic, bool ignoreVis, bool ignoreVisTest)
		{
			auto& state = Current();
			if (!level::CurrentLevel())
				return state.addWorldLight(light, zBuffer, lightingState, info, origin, vis, dynamic, ignoreVis, ignoreVisTest);
			if (static_cast<const EngineLight*>(light)->type == world::EmitSkylight)
			{
				engine::SkyOnMiss sky;
				return state.addWorldLight(light, zBuffer, lightingState, info, origin, vis, dynamic, true, ignoreVisTest);
			}
			return state.addWorldLight(light, zBuffer, lightingState, info, origin, vis, dynamic, true, ignoreVisTest);
		}

		const std::byte* ComputeStaticHook(std::byte* cache, const float* origin, int leaf, bool staticProp)
		{
			auto& state = Current();
			const auto* vis = state.original(cache, origin, leaf, staticProp);
			auto snapshot = state.snapshot.load();
			if (snapshot && snapshot->level)
				return LightOnLevel(state, *snapshot, cache, origin, vis, staticProp);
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

		auto addWorldLightDetour = Detour::Create(reinterpret_cast<void*>(code + *addWorldLight), reinterpret_cast<void*>(&AddWorldLightHook));
		if (!addWorldLightDetour)
			return std::unexpected(addWorldLightDetour.error());
		state.addWorldLight = addWorldLightDetour->Original<AddWorldLightFn>();
		if (auto enabled = addWorldLightDetour->Enable(); !enabled)
			return enabled;
		state.addWorldLightDetour = std::move(*addWorldLightDetour);
		state.initCache = reinterpret_cast<InitCacheFn>(code + *initCache - InitCacheStart);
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

		auto frame = engine::ClientFrame().value_or(math::Vector3d{});
		auto level = level::CurrentLevel();
		// nothing that goes into the key changed
		if (state.keyed && state.frame == frame && level == state.keyLevel)
			return;

		auto snapshot = std::make_shared<Snapshot>();
		snapshot->frame = frame;
		if (level && level->light.Baked())
		{
			snapshot->level = level;
			for (const auto& light : level->light.worldLights)
				snapshot->lights.push_back(Placed(light, frame));
		}
		if (auto old = state.snapshot.exchange(std::move(snapshot)))
			state.retired.emplace_back(std::move(old), RetiredUpdates);
		state.keyed = true;
		state.frame = frame;
		state.keyLevel = level;
		// its entries are keyed by frame-relative position, and hold the old lights
		state.initCache();
	}
}
