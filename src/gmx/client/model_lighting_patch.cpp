#include "gmx/client/model_lighting_patch.h"

#include "gmx/client/model_lighting_sites.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/trace_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/level/level.h"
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

		/// Where CBaseLightCache keeps what's set, from model_lighting_sites.h
		struct CacheLayout
		{
			std::ptrdiff_t hasSkylight = 0;
			std::ptrdiff_t staticState = 0;
			std::ptrdiff_t stateLightCount = 0;
			std::ptrdiff_t lightingFlags = 0;
			std::ptrdiff_t lightStyles = 0;
			std::size_t lightStyleBytes = 0;
		};

		struct State
		{
			CacheLayout layout;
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
		std::byte* SetAmbient(const CacheLayout& layout, std::byte* cache, const level::Level::Cube& cube, bool staticProp)
		{
			auto* lightingState = cache + layout.staticState;
			std::memcpy(lightingState, cube.data(), sizeof(cube));
			std::int32_t none = 0;
			std::memcpy(lightingState + layout.stateLightCount, &none, sizeof(none));
			cache[layout.hasSkylight] = std::byte{0};
			if (!staticProp)
			{
				std::uint32_t flags;
				std::memcpy(&flags, cache + layout.lightingFlags, sizeof(flags));
				flags &= ~LightStyleFlags;
				std::memcpy(cache + layout.lightingFlags, &flags, sizeof(flags));
				std::memset(cache + layout.lightStyles, 0, layout.lightStyleBytes);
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
			auto* lightingState = SetAmbient(state.layout, cache, *cube, staticProp);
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

		std::expected<CacheLayout, std::string> LocateLayout()
		{
			CacheLayout layout;
			std::string error;
			auto read = [&]<class T>(const Value<T>& value, T& out) {
				if (auto got = value.Get())
					out = *got;
				else if (error.empty())
					error = got.error();
			};
			read(sites::CacheHasSkylight, layout.hasSkylight);
			read(sites::CacheStaticState, layout.staticState);
			read(sites::StateLightCount, layout.stateLightCount);
			read(sites::CacheLightingFlags, layout.lightingFlags);
			read(sites::CacheLightStyles, layout.lightStyles);
			read(sites::LightStyleBytes, layout.lightStyleBytes);
			if (!error.empty())
				return std::unexpected(error);
			// the ambient cube is copied over r_boxcolor, which numlights follows
			if (layout.stateLightCount != static_cast<std::ptrdiff_t>(sizeof(level::Level::Cube)))
				return std::unexpected("LightingState_t's ambient cube isn't the size GMX's is");
			return layout;
		}
	}

	std::expected<void, std::string> ModelLightingPatch::Apply(const ModuleImage& image)
	{
		auto& state = Current();
		auto computeStatic = sites::ComputeStaticLighting.Resolve(image);
		if (!computeStatic)
			return std::unexpected(computeStatic.error());
		auto addWorldLight = sites::AddWorldLight.Resolve(image);
		if (!addWorldLight)
			return std::unexpected(addWorldLight.error());
		auto initCache = sites::InitLightingCache.Resolve(image);
		if (!initCache)
			return std::unexpected(initCache.error());
		auto layout = LocateLayout();
		if (!layout)
			return std::unexpected(layout.error());
		state.layout = *layout;

		auto addWorldLightDetour = Detour::Create(reinterpret_cast<void*>(addWorldLight->Address()), reinterpret_cast<void*>(&AddWorldLightHook));
		if (!addWorldLightDetour)
			return std::unexpected(addWorldLightDetour.error());
		state.addWorldLight = addWorldLightDetour->Original<AddWorldLightFn>();
		if (auto enabled = addWorldLightDetour->Enable(); !enabled)
			return enabled;
		state.addWorldLightDetour = std::move(*addWorldLightDetour);
		state.initCache = reinterpret_cast<InitCacheFn>(initCache->Address());
		auto detour = Detour::Create(reinterpret_cast<void*>(computeStatic->Address()), reinterpret_cast<void*>(&ComputeStaticHook));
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
