#include "gmx/client/world_effects_patch.h"

#include "gmx/client/world_effects_sites.h"
#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/level/level.h"
#include "gmx/memory/code.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <span>

namespace gmx::client
{
	namespace
	{
		// the interfaces' versions; their sites and slots are in world_effects_sites.h
		constexpr const char* EffectsVersion = "VEngineEffects001";
		constexpr const char* ShadowMgrVersion = "VEngineShadowMgr002";

		/// ShadowCreateFlags_t SHADOW_FLASHLIGHT
		constexpr int FlashlightShadow = 1 << 1;
		constexpr std::uint16_t NoShadow = 0xffff;

		/// dlight_t: flags, origin, radius, ColorRGBExp32, die, decay, minlight, key, style, direction, inner and outer angle
		struct DLight
		{
			int flags;
			float origin[3];
			float radius;
			std::uint8_t r, g, b;
			std::int8_t exponent;
			float die;
			float decay;
			float minLight;
			int key;
			int style;
			float direction[3];
			float innerAngle;
			float outerAngle;
		};
		static_assert(sizeof(DLight) == 64);
		constexpr int MaxDLights = 32;
		/// DLIGHT_NO_WORLD_ILLUMINATION
		constexpr int NoWorldIllumination = 0x1;

		using DecalColorShootFn = void (*)(void* self, int texture, int entity, const void* model, const float* modelOrigin, const float* modelAngles,
			const float* position, const float* sAxis, int flags, const std::uint8_t* color);
		using PlayerDecalShootFn = void (*)(void* self, void* material, void* userData, int entity, const void* model, const float* modelOrigin,
			const float* modelAngles, const float* position, const float* sAxis, int flags, const std::uint8_t* color);
		using CreateShadowExFn = std::uint16_t (*)(void* self, void* material, void* modelMaterial, void* proxy, int flags);
		using DestroyShadowFn = void (*)(void* self, std::uint16_t handle);
		using SetShadowMaterialFn = void (*)(void* self, std::uint16_t handle, void* material, void* modelMaterial, void* proxy);
		using ProjectShadowFn = void (*)(void* self, std::uint16_t handle, const float* origin, const float* direction, const float* worldToShadow,
			const float* size, int leafCount, const int* leaves, float maxHeight, float falloffOffset, float falloffAmount, const float* casterOrigin);
		using ProjectFlashlightFn = void (*)(void* self, std::uint16_t handle, const float* worldToShadow, int leafCount, const int* leaves);
		using EnableShadowFn = void (*)(void* self, std::uint16_t handle, bool enable);
		using CommandFn = void (*)(const void* command);

		struct State
		{
			std::vector<Detour> detours;
			DecalColorShootFn decalColorShoot = nullptr;
			PlayerDecalShootFn playerDecalShoot = nullptr;
			CreateShadowExFn createShadowEx = nullptr;
			DestroyShadowFn destroyShadow = nullptr;
			SetShadowMaterialFn setShadowMaterial = nullptr;
			ProjectShadowFn projectShadow = nullptr;
			ProjectFlashlightFn projectFlashlight = nullptr;
			EnableShadowFn enableShadow = nullptr;
			CommandFn clearDecals = nullptr;

			std::mutex mutex;
			std::vector<WorldDecal> decals;
			std::uint64_t clears = 0;
			std::unordered_map<std::uint16_t, WorldShadow> shadows;
			void* effects = nullptr;
			void* shadowMgr = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		/// The slots called rather than hooked, -1 where not known
		struct Slots
		{
			int decalNameFromIndex = -1;
			int getActiveDLights = -1;
			int getInfo = -1;
			int setFlashlightRenderState = -1;
		};

		std::expected<Slots, std::string> ReadSlots()
		{
			Slots slots;
			std::string error;
			auto read = [&](const Value<int>& value, int& out) {
				if (auto got = value.Get())
					out = *got;
				else if (error.empty())
					error = got.error();
			};
			read(sites::DecalNameFromIndexSlot, slots.decalNameFromIndex);
			read(sites::GetActiveDLightsSlot, slots.getActiveDLights);
			read(sites::GetInfoSlot, slots.getInfo);
			read(sites::SetFlashlightRenderStateSlot, slots.setFlashlightRenderState);
			if (!error.empty())
				return std::unexpected(error);
			return slots;
		}

		/// Read once
		const Slots& KnownSlots()
		{
			static const Slots slots = ReadSlots().value_or(Slots{});
			return slots;
		}

		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return reinterpret_cast<Fn>((*static_cast<void***>(object))[slot]);
		}

		void* Interface(const char* version)
		{
			using CreateInterfaceFn = void* (*)(const char* name, int* code);
			auto* engine = GetModuleHandleA("engine.dll");
			auto create = engine ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(engine, "CreateInterface")) : nullptr;
			return create ? create(version, nullptr) : nullptr;
		}

		void* Effects()
		{
			auto& state = Current();
			if (!state.effects)
				state.effects = Interface(EffectsVersion);
			return state.effects;
		}

		void* ShadowMgr()
		{
			auto& state = Current();
			if (!state.shadowMgr)
				state.shadowMgr = Interface(ShadowMgrVersion);
			return state.shadowMgr;
		}

		math::Vector3d Frame()
		{
			return engine::ClientFrame().value_or(math::Vector3d{});
		}

		math::Vector3d World(const float* point)
		{
			return Frame() + math::Vector3d{point[0], point[1], point[2]};
		}

		/// Only shot at the world, on a GMX map
		void Record(WorldDecal decal, int entity, const float* position, const float* sAxis, const std::uint8_t* color)
		{
			if (entity != 0 || !position || !level::CurrentLevel())
				return;
			decal.position = World(position);
			if (sAxis)
				decal.sAxis = math::Vector3d{sAxis[0], sAxis[1], sAxis[2]};
			if (color)
				decal.color = (static_cast<std::uint32_t>(color[3]) << 24) | (static_cast<std::uint32_t>(color[0]) << 16) |
					(static_cast<std::uint32_t>(color[1]) << 8) | color[2];
			auto& state = Current();
			std::scoped_lock lock(state.mutex);
			state.decals.push_back(std::move(decal));
		}

		void DecalColorShootHook(void* self, int texture, int entity, const void* model, const float* modelOrigin, const float* modelAngles,
			const float* position, const float* sAxis, int flags, const std::uint8_t* color)
		{
			auto& state = Current();
			state.decalColorShoot(self, texture, entity, model, modelOrigin, modelAngles, position, sAxis, flags, color);
			if (entity != 0 || !level::CurrentLevel())
				return;
			const char* name = Virtual<const char* (*)(void*, int)>(self, KnownSlots().decalNameFromIndex)(self, texture);
			if (!name || !*name)
				return;
			WorldDecal decal;
			decal.name = name;
			Record(std::move(decal), entity, position, sAxis, color);
		}

		void PlayerDecalShootHook(void* self, void* material, void* userData, int entity, const void* model, const float* modelOrigin,
			const float* modelAngles, const float* position, const float* sAxis, int flags, const std::uint8_t* color)
		{
			Current().playerDecalShoot(self, material, userData, entity, model, modelOrigin, modelAngles, position, sAxis, flags, color);
			if (!material)
				return;
			WorldDecal decal;
			decal.material = material;
			decal.proxy = userData;
			Record(std::move(decal), entity, position, sAxis, color);
		}

		std::uint16_t CreateShadowExHook(void* self, void* material, void* modelMaterial, void* proxy, int flags)
		{
			auto& state = Current();
			auto handle = state.createShadowEx(self, material, modelMaterial, proxy, flags);
			if (handle == NoShadow)
				return handle;
			state.shadowMgr = self;
			std::scoped_lock lock(state.mutex);
			auto& shadow = state.shadows[handle];
			shadow = {};
			shadow.material = material;
			shadow.proxy = proxy;
			shadow.flashlight = (flags & FlashlightShadow) != 0;
			return handle;
		}

		void DestroyShadowHook(void* self, std::uint16_t handle)
		{
			auto& state = Current();
			state.destroyShadow(self, handle);
			std::scoped_lock lock(state.mutex);
			state.shadows.erase(handle);
		}

		void SetShadowMaterialHook(void* self, std::uint16_t handle, void* material, void* modelMaterial, void* proxy)
		{
			auto& state = Current();
			state.setShadowMaterial(self, handle, material, modelMaterial, proxy);
			std::scoped_lock lock(state.mutex);
			if (auto found = state.shadows.find(handle); found != state.shadows.end())
			{
				found->second.material = material;
				found->second.proxy = proxy;
			}
		}

		void ProjectShadowHook(void* self, std::uint16_t handle, const float* origin, const float* direction, const float* worldToShadow,
			const float* size, int leafCount, const int* leaves, float maxHeight, float falloffOffset, float falloffAmount, const float* casterOrigin)
		{
			auto& state = Current();
			state.projectShadow(self, handle, origin, direction, worldToShadow, size, leafCount, leaves, maxHeight, falloffOffset, falloffAmount,
				casterOrigin);
			std::scoped_lock lock(state.mutex);
			if (auto found = state.shadows.find(handle); found != state.shadows.end())
			{
				found->second.frame = Frame();
				++found->second.projections;
			}
		}

		void ProjectFlashlightHook(void* self, std::uint16_t handle, const float* worldToShadow, int leafCount, const int* leaves)
		{
			auto& state = Current();
			state.projectFlashlight(self, handle, worldToShadow, leafCount, leaves);
			std::scoped_lock lock(state.mutex);
			if (auto found = state.shadows.find(handle); found != state.shadows.end() && worldToShadow)
			{
				found->second.frame = Frame();
				std::memcpy(found->second.worldToTexture.data(), worldToShadow, sizeof(float) * 16);
				++found->second.projections;
			}
		}

		void EnableShadowHook(void* self, std::uint16_t handle, bool enable)
		{
			auto& state = Current();
			state.enableShadow(self, handle, enable);
			std::scoped_lock lock(state.mutex);
			if (auto found = state.shadows.find(handle); found != state.shadows.end())
				found->second.enabled = enable;
		}

		void ClearDecalsHook(const void* command)
		{
			auto& state = Current();
			state.clearDecals(command);
			std::scoped_lock lock(state.mutex);
			state.decals.clear();
			++state.clears;
		}

		/// A ConCommand's callback, from its static constructor: lea r8, callback, then lea rdx, its name, a few
		/// instructions on (engine.dll 0x18000df84 for r_cleardecals in 2026.09.17)
		std::expected<std::uintptr_t, std::string> CommandCallback(const ModuleImage& image, std::string_view name)
		{
			std::string text(name);
			text.push_back('\0');
			auto bytes = std::as_bytes(std::span(text));
			std::uintptr_t found = 0;
			for (auto at = image.image.begin(); (at = std::search(at, image.image.end(), bytes.begin(), bytes.end())) != image.image.end(); ++at)
			{
				if (at == image.image.begin() || *(at - 1) == std::byte{0})
				{
					found = image.base + static_cast<std::uintptr_t>(at - image.image.begin());
					break;
				}
			}
			if (!found)
				return std::unexpected(std::format("no \"{}\" in engine.dll", name));
			auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
			for (std::size_t i = 0x18; i + 7 <= image.code.size(); ++i)
			{
				auto at = code + i;
				// lea rdx, [rip + name]
				if (ReadAt<std::uint8_t>(at) != 0x48 || ReadAt<std::uint8_t>(at + 1) != 0x8D || ReadAt<std::uint8_t>(at + 2) != 0x15 ||
					RelativeTarget(at + 3) != found)
					continue;
				for (std::uintptr_t back = at - 7; back + 0x18 >= at; --back)
				{
					// lea r8, [rip + callback]
					if (ReadAt<std::uint8_t>(back) == 0x4C && ReadAt<std::uint8_t>(back + 1) == 0x8D && ReadAt<std::uint8_t>(back + 2) == 0x05)
						return RelativeTarget(back + 3);
				}
			}
			return std::unexpected(std::format("{}'s ConCommand isn't made as expected", name));
		}
	}

	std::vector<WorldDecal> TakeWorldDecals()
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		std::vector<WorldDecal> taken;
		taken.swap(state.decals);
		return taken;
	}

	std::uint64_t WorldDecalClears()
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		return state.clears;
	}

	const std::unordered_map<std::uint16_t, WorldShadow>& WorldShadows()
	{
		return Current().shadows;
	}

	const ShadowInfo* ShadowInfoOf(std::uint16_t handle)
	{
		auto* manager = ShadowMgr();
		auto slot = KnownSlots().getInfo;
		if (!manager || slot < 0)
			return nullptr;
		return Virtual<const ShadowInfo* (*)(void*, std::uint16_t)>(manager, slot)(manager, handle);
	}

	bool SetFlashlightRenderState(std::uint16_t handle)
	{
		auto* manager = ShadowMgr();
		auto slot = KnownSlots().setFlashlightRenderState;
		if (!manager || slot < 0)
			return false;
		Virtual<void (*)(void*, std::uint16_t)>(manager, slot)(manager, handle);
		return true;
	}

	std::vector<WorldLight> ActiveWorldLights()
	{
		std::vector<WorldLight> lights;
		auto* effects = Effects();
		auto slot = KnownSlots().getActiveDLights;
		if (!effects || slot < 0)
			return lights;
		DLight* list[MaxDLights] = {};
		int count = Virtual<int (*)(void*, DLight**)>(effects, slot)(effects, list);
		auto frame = Frame();
		for (int i = 0; i < std::min(count, MaxDLights); ++i)
		{
			const auto* light = list[i];
			if (!light || (light->flags & NoWorldIllumination) || !(light->radius > 0.0f))
				continue;
			float scale = std::ldexp(1.0f / 255.0f, light->exponent);
			WorldLight out;
			out.origin = frame + math::Vector3d{light->origin[0], light->origin[1], light->origin[2]};
			out.radius = light->radius;
			out.color = {light->r * scale, light->g * scale, light->b * scale};
			out.direction = {light->direction[0], light->direction[1], light->direction[2]};
			out.innerAngle = light->innerAngle;
			out.outerAngle = light->outerAngle;
			out.minLight = light->minLight;
			lights.push_back(out);
		}
		return lights;
	}

	std::expected<void, std::string> WorldEffectsPatch::Apply(const ModuleImage& image)
	{
		std::string error;
		auto resolve = [&](const Site& site) -> std::uintptr_t {
			auto found = site.Resolve(image);
			if (!found && error.empty())
				error = found.error();
			return found ? found->Address() : 0;
		};
		auto decalColorShoot = resolve(sites::DecalColorShoot);
		auto playerDecalShoot = resolve(sites::PlayerDecalShoot);
		auto createShadowEx = resolve(sites::CreateShadowEx);
		auto destroyShadow = resolve(sites::DestroyShadow);
		auto setShadowMaterial = resolve(sites::SetShadowMaterial);
		auto projectShadow = resolve(sites::ProjectShadow);
		auto projectFlashlight = resolve(sites::ProjectFlashlight);
		auto enableShadow = resolve(sites::EnableShadow);
		if (!error.empty())
			return std::unexpected(error);
		if (auto slots = ReadSlots(); !slots)
			return std::unexpected(slots.error());
		auto clear = CommandCallback(image, "r_cleardecals");
		if (!clear)
			return std::unexpected(clear.error());

		auto& state = Current();
		auto hook = [&]<class Fn>(std::uintptr_t target, Fn replacement, Fn& original) -> std::expected<void, std::string> {
			auto detour = Detour::Create(reinterpret_cast<void*>(target), reinterpret_cast<void*>(replacement));
			if (!detour)
				return std::unexpected(detour.error());
			original = detour->Original<Fn>();
			if (auto enabled = detour->Enable(); !enabled)
				return enabled;
			state.detours.push_back(std::move(*detour));
			return {};
		};
		for (auto hooked : {
				 hook(decalColorShoot, &DecalColorShootHook, state.decalColorShoot),
				 hook(playerDecalShoot, &PlayerDecalShootHook, state.playerDecalShoot),
				 hook(createShadowEx, &CreateShadowExHook, state.createShadowEx),
				 hook(destroyShadow, &DestroyShadowHook, state.destroyShadow),
				 hook(setShadowMaterial, &SetShadowMaterialHook, state.setShadowMaterial),
				 hook(projectShadow, &ProjectShadowHook, state.projectShadow),
				 hook(projectFlashlight, &ProjectFlashlightHook, state.projectFlashlight),
				 hook(enableShadow, &EnableShadowHook, state.enableShadow),
				 hook(*clear, &ClearDecalsHook, state.clearDecals),
			 })
		{
			if (!hooked)
				return hooked;
		}
		return {};
	}
}
