#include "gmx/vphysics/mindist_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/vphysics/ivp.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		// Both recalcs up to their difference: side 0's object, its environment's time code, the recalc stamp
		constexpr const char* RecalcStart =
			"40 57 48 81 EC 70 08 00 00 48 8B 41 48 48 8B F9 48 8B 50 30 8B 82 A0 01 00 00 39 81 C0 00 00 00 75 0E "
			"B8 04 00 00 00 48 81 C4 70 08 00 00 5F C3 48 89 AC 24 88 08 00 00 4C 8B C7 48 89 B4 24 90 08 00 00 33 ED "
			"4C 89 B4 24 68 08 00 00 4C 89 BC 24 60 08 00 00 4C 8D 3D ?? ?? ?? ?? 48 89 9C 24 80 08 00 00 89 81 C0 00 00 00 "
			"48 89 7C 24 20 89 AC 24 50 08 00 00 ";
		// ...then a step budget of 0 or 20, and both sides' features
		constexpr const char* RecalcTail = "89 6C 24 28 66 0F 1F 44 00 00 49 8B 40 50 0F 18 10 49 8B 80 88 00 00 00 0F 18 10";
		constexpr const char* RecalcExactTail = "C7 44 24 28 14 00 00 00 66 90 49 8B 40 50 0F 18 10 49 8B 80 88 00 00 00 0F 18 10";

		// IVP_Real_Object::get_cache_object: the cache, its reference count, the object's movement state, validity
		constexpr const char* GetCacheObjectPattern =
			"48 89 5C 24 08 57 48 83 EC 20 48 8B 41 70 48 8B D9 48 85 C0 75 17 48 8B 49 30 48 8B D3 48 8B 89 D8 00 00 00 "
			"E8 ?? ?? ?? ?? 48 89 43 70 FF 80 C4 00 00 00 80 7B 78 08 7D 1B 48 8B 4B 70 48 8B 53 30 8B 81 C0 00 00 00 "
			"39 82 A0 01 00 00 7E 14 E8";

		// IVP_Cache_Object::update_cache_object writing the core position and the object origin
		constexpr const char* CacheRefreshPattern =
			"F2 0F 58 99 50 01 00 00 F2 0F 11 9B A0 00 00 00 48 8D 6B 40 F2 0F 11 93 A8 00 00 00 48 8B D5 "
			"F2 0F 11 83 B0 00 00 00 48 8B CF F2 0F 11 1B F2 0F 11 53 08 F2 0F 11 43 10";

		// A constraint system's penetration push reading a pair's cores and their origins
		constexpr const char* CoreOriginPattern =
			"4C 8B BA E8 00 00 00 4C 8B 2C C1 48 8D 4C 24 ?? 4D 8B B5 E8 00 00 00 F2 41 0F 10 86 F0 00 00 00 F2 41 0F 5C 87";

		// IVP_Mindist
		constexpr std::ptrdiff_t MindistObjects[2] = {0x48, 0x80};
		constexpr std::ptrdiff_t MindistStamp = 0xC0;
		// IVP_Real_Object
		constexpr std::ptrdiff_t ObjectEnvironment = 0x30;
		constexpr std::ptrdiff_t ObjectCore = 0xE8;
		// IVP_Environment
		constexpr std::ptrdiff_t EnvironmentTimeCode = 0x1A0;
		// IVP_Core: its matrix's origin, and the position the caches are made from
		constexpr std::ptrdiff_t CoreOrigin = 0xF0;
		constexpr std::ptrdiff_t CorePosition = 0x150;
		// IVP_Cache_Object
		constexpr std::ptrdiff_t CacheCorePosition = 0x0;
		constexpr std::ptrdiff_t CacheObjectOrigin = 0xA0;
		constexpr std::ptrdiff_t CacheReferences = 0xC4;

		using RecalcFn = int (*)(void* mindist);
		using GetCacheObjectFn = void* (*)(void* object);

		struct Saved
		{
			double* at;
			std::array<double, 3> value;
		};

		struct State
		{
			MindistSites sites;
			std::vector<Detour> detours;
			RecalcFn recalc = nullptr;
			RecalcFn recalcExact = nullptr;
			GetCacheObjectFn getCacheObject = nullptr;
		};

		std::optional<State>& Installed()
		{
			static std::optional<State> state;
			return state;
		}

		std::byte* At(void* base, std::ptrdiff_t offset)
		{
			return static_cast<std::byte*>(base) + offset;
		}

		template <class T>
		T Field(void* base, std::ptrdiff_t offset)
		{
			return ReadAt<T>(reinterpret_cast<std::uintptr_t>(At(base, offset)));
		}

		void Save(std::vector<Saved>& saved, void* base, std::ptrdiff_t offset)
		{
			auto at = reinterpret_cast<double*>(At(base, offset));
			if (std::ranges::none_of(saved, [&](const Saved& s) { return s.at == at; }))
				saved.push_back({at, {at[0], at[1], at[2]}});
		}

		int Recalc(const State& state, RecalcFn original, void* mindist)
		{
			void* objects[2] = {Field<void*>(mindist, MindistObjects[0]), Field<void*>(mindist, MindistObjects[1])};
			if (!objects[0] || !objects[1])
				return original(mindist);

			// already done this PSI
			void* environment = Field<void*>(objects[0], ObjectEnvironment);
			if (Field<int>(mindist, MindistStamp) == Field<int>(environment, EnvironmentTimeCode))
				return original(mindist);

			void* cores[2] = {Field<void*>(objects[0], ObjectCore), Field<void*>(objects[1], ObjectCore)};
			if (!cores[0] || !cores[1])
				return original(mindist);

			const double* far = nullptr;
			for (void* core : cores)
			{
				auto position = reinterpret_cast<const double*>(At(core, CorePosition));
				if (!far && IsFarIvp(position))
					far = position;
			}
			if (!far)
				return original(mindist);
			std::array<double, 3> shift = {far[0], far[1], far[2]};

			thread_local std::vector<Saved> saved;
			saved.clear();
			for (int i = 0; i < 2; ++i)
			{
				// brought up to date the way the search would, so it doesn't redo it from shifted cores
				void* cache = state.getCacheObject(objects[i]);
				--*reinterpret_cast<int*>(At(cache, CacheReferences));

				Save(saved, cache, CacheCorePosition);
				Save(saved, cache, CacheObjectOrigin);
				Save(saved, cores[i], CorePosition);
				Save(saved, cores[i], CoreOrigin);
			}

			for (const Saved& s : saved)
			{
				for (int k = 0; k < 3; ++k)
					s.at[k] = s.value[k] - shift[k];
			}

			int result = original(mindist);

			for (const Saved& s : saved)
				std::copy(s.value.begin(), s.value.end(), s.at);
			return result;
		}

		int RecalcHook(void* mindist)
		{
			const State& state = *Installed();
			return Recalc(state, state.recalc, mindist);
		}

		int RecalcExactHook(void* mindist)
		{
			const State& state = *Installed();
			return Recalc(state, state.recalcExact, mindist);
		}

		std::expected<std::uintptr_t, std::string> FindUnique(const ModuleImage& image, const std::string& pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", what, signature.error()));
			auto offset = signature->FindUnique(image.code);
			if (!offset)
				return std::unexpected(std::format("{}: {}", what, offset.error()));
			return reinterpret_cast<std::uintptr_t>(image.code.data()) + *offset;
		}

		template <class Fn>
		std::expected<void, std::string> Hook(State& state, std::uintptr_t target, Fn hook, Fn& original)
		{
			auto detour = Detour::Create(reinterpret_cast<void*>(target), reinterpret_cast<void*>(hook));
			if (!detour)
				return std::unexpected(detour.error());
			original = detour->Original<Fn>();
			state.detours.push_back(std::move(*detour));
			return {};
		}
	}

	std::expected<MindistSites, std::string> MindistSites::Locate(const ModuleImage& image)
	{
		auto recalc = FindUnique(image, std::string(RecalcStart) + RecalcTail, "IVP_Mindist recalc");
		if (!recalc)
			return std::unexpected(recalc.error());
		auto recalcExact = FindUnique(image, std::string(RecalcStart) + RecalcExactTail, "IVP_Mindist exact recalc");
		if (!recalcExact)
			return std::unexpected(recalcExact.error());
		auto getCacheObject = FindUnique(image, GetCacheObjectPattern, "IVP_Real_Object::get_cache_object");
		if (!getCacheObject)
			return std::unexpected(getCacheObject.error());
		if (auto refresh = FindUnique(image, CacheRefreshPattern, "IVP_Cache_Object refresh"); !refresh)
			return std::unexpected(refresh.error());
		if (auto origins = FindUnique(image, CoreOriginPattern, "IVP_Core origin"); !origins)
			return std::unexpected(origins.error());

		return MindistSites{.recalc = *recalc, .recalcExact = *recalcExact, .getCacheObject = *getCacheObject};
	}

	std::expected<void, std::string> MindistPrecisionPatch::Apply(const ModuleImage& image)
	{
		auto sites = MindistSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto& state = Installed();
		state.emplace();
		state->sites = *sites;
		state->getCacheObject = reinterpret_cast<GetCacheObjectFn>(sites->getCacheObject);

		for (auto hooked : {
				 Hook(*state, sites->recalc, &RecalcHook, state->recalc),
				 Hook(*state, sites->recalcExact, &RecalcExactHook, state->recalcExact),
			 })
		{
			if (!hooked)
			{
				state.reset();
				return hooked;
			}
		}
		for (auto& detour : state->detours)
		{
			if (auto enabled = detour.Enable(); !enabled)
			{
				state.reset();
				return enabled;
			}
		}
		return {};
	}
}
