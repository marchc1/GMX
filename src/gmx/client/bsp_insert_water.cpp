#include "gmx/client/bsp_insert_water.h"

#include "gmx/client/bsp_insert_renderer.h"
#include "gmx/client/game_files.h"
#include "gmx/client/level_renderer.h"
#include "gmx/engine/client_view_patch.h"

#include <windows.h>

#include <array>
#include <map>
#include <optional>

namespace gmx::client
{
	namespace
	{
		constexpr const char* MaterialSystemVersion = "VMaterialSystem080";
		// IMaterialSystem: FindMaterial(name, group, complain, prefix), GetRenderContext
		constexpr int FindMaterialSlot = 71;
		constexpr int GetRenderContextSlot = 98;
		// IMaterial::AddRef
		constexpr int MaterialAddRefSlot = 12;
		// IMatRenderContext (CMatQueuedRenderContext's in materialsystem.dll in 2026.09.17): BeginRender, EndRender,
		// FogMode 0x1800313a0, FogStart 0x180031410, FogEnd 0x1800312c0, SetFogZ 0x180033480, FogColor3fv 0x1800311a0,
		// FogMaxDensity 0x180031330
		constexpr int BeginRenderSlot = 0;
		constexpr int EndRenderSlot = 1;
		constexpr int FogModeSlot = 41;
		constexpr int FogStartSlot = 42;
		constexpr int FogEndSlot = 43;
		constexpr int SetFogZSlot = 44;
		constexpr int FogColor3fvSlot = 47;
		constexpr int FogMaxDensitySlot = 165;
		// MaterialFogMode_t
		constexpr int FogNone = 0;
		constexpr int FogLinear = 1;
		constexpr int FogLinearBelowFogZ = 2;

		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return (*reinterpret_cast<Fn**>(object))[slot];
		}

		struct Fog
		{
			bool enabled = false;
			std::array<float, 3> colour{};
			float start = 0.0f;
			float end = 0.0f;
		};

		/// A water material, read once: the engine's IMaterial for it, its $bottommaterial and its fog
		struct WaterMaterial
		{
			void* material = nullptr;
			std::string bottom;
			Fog fog;
		};

		struct State
		{
			void* materials = nullptr;
			std::map<std::string, WaterMaterial, std::less<>> known;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		const WaterMaterial& Material(const std::string& name, const char* group)
		{
			auto& state = Current();
			if (auto found = state.known.find(name); found != state.known.end())
				return found->second;
			WaterMaterial made;
			made.material = Virtual<void* (*)(void*, const char*, const char*, bool, const char*)>(state.materials, FindMaterialSlot)(state.materials,
				name.c_str(), group, true, nullptr);
			if (made.material)
				Virtual<void (*)(void*)>(made.material, MaterialAddRefSlot)(made.material);
			if (auto vmt = LoadVmt("materials/" + Normalized(name) + ".vmt"))
			{
				made.bottom = std::string(vmt->Get("$bottommaterial").value_or(""));
				made.fog.enabled = vmt->Number("$fogenable").value_or(0.0) != 0.0;
				if (auto colour = vmt->Get("$fogcolor"); colour && ColourOf(*colour))
					made.fog.colour = *ColourOf(*colour);
				made.fog.start = static_cast<float>(vmt->Number("$fogstart").value_or(0.0));
				made.fog.end = static_cast<float>(vmt->Number("$fogend").value_or(0.0));
			}
			return state.known.emplace(name, std::move(made)).first->second;
		}

		/// The surface's material, or its bottom's from under it
		const WaterMaterial& Seen(const std::string& surface, bool eyeIn)
		{
			const auto& top = Material(surface, "World textures");
			if (!eyeIn || top.bottom.empty())
				return top;
			return Material(top.bottom, "Other textures");
		}

		/// An insert's water or a sea, the one the eye is in, else the nearer
		std::optional<SeenWater> AnySeenFrom(const math::Vector3d& eye)
		{
			auto water = WaterSeenFrom(eye);
			auto sea = SeaSeenFrom(eye);
			if (!water || (sea && (sea->eyeIn > water->eyeIn || (sea->eyeIn == water->eyeIn && sea->distance < water->distance))))
				return sea;
			return water;
		}

		std::optional<SeenWater> AnyById(int id)
		{
			return id >= SeaWaterIds ? SeaById(id) : WaterById(id);
		}

		bool BoxInAny(int id, const math::Vector3d& mins, const math::Vector3d& maxs)
		{
			return id >= SeaWaterIds ? BoxInSea(id, mins, maxs) : BoxInWater(id, mins, maxs);
		}

		bool SeenFrom(const math::Vector3d& eye, engine::ViewWater& out)
		{
			auto water = AnySeenFrom(eye);
			if (!water)
				return false;
			const auto& material = Seen(water->material, water->eyeIn);
			if (!material.material)
				return false;
			out = {water->id, water->eyeIn, static_cast<float>(water->distance), static_cast<float>(water->height), material.material};
			return true;
		}

		void SetFog(int id, bool eyeAbove)
		{
			auto& state = Current();
			auto water = AnyById(id);
			auto* context = Virtual<void* (*)(void*)>(state.materials, GetRenderContextSlot)(state.materials);
			if (!context)
				return;
			Virtual<void (*)(void*)>(context, BeginRenderSlot)(context);
			const auto* material = water ? &Seen(water->material, !eyeAbove) : nullptr;
			if (material && material->fog.enabled)
			{
				Virtual<void (*)(void*, float)>(context, SetFogZSlot)(context, static_cast<float>(water->height));
				Virtual<void (*)(void*, int)>(context, FogModeSlot)(context, eyeAbove ? FogLinearBelowFogZ : FogLinear);
				Virtual<void (*)(void*, const float*)>(context, FogColor3fvSlot)(context, material->fog.colour.data());
				Virtual<void (*)(void*, float)>(context, FogStartSlot)(context, material->fog.start);
				Virtual<void (*)(void*, float)>(context, FogEndSlot)(context, material->fog.end);
				Virtual<void (*)(void*, float)>(context, FogMaxDensitySlot)(context, 1.0f);
			}
			else
				Virtual<void (*)(void*, int)>(context, FogModeSlot)(context, FogNone);
			Virtual<void (*)(void*)>(context, EndRenderSlot)(context);
		}
	}

	std::expected<void, std::string> InstallBspInsertWater()
	{
		auto& state = Current();
		auto* module = GetModuleHandleA("materialsystem.dll");
		using CreateInterfaceFn = void* (*)(const char* name, int* code);
		auto create = module ? reinterpret_cast<CreateInterfaceFn>(GetProcAddress(module, "CreateInterface")) : nullptr;
		state.materials = create ? create(MaterialSystemVersion, nullptr) : nullptr;
		if (!state.materials)
			return std::unexpected("no material system");
		engine::SetWaterQueries({&SeenFrom, &SetFog, &BoxInAny});
		return {};
	}
}
