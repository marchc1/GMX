#include "gmx/vphysics/mindist_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/vphysics/ivp.h"
#include "gmx/vphysics/ivp_sites.h"
#include "gmx/vphysics/mindist_sites.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string>
#include <type_traits>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		/// The IVP fields the recalcs' hook reads, from sites::
		struct Layout
		{
			std::ptrdiff_t mindistObjects[2] = {};
			std::ptrdiff_t mindistStamp = 0;
			std::ptrdiff_t objectEnvironment = 0;
			std::ptrdiff_t objectCore = 0;
			std::ptrdiff_t environmentTimeCode = 0;
			std::ptrdiff_t coreOrigin = 0;
			std::ptrdiff_t corePosition = 0;
			std::ptrdiff_t cacheCorePosition = 0;
			std::ptrdiff_t cacheObjectOrigin = 0;
			std::ptrdiff_t cacheReferences = 0;
		};

		std::expected<Layout, std::string> LoadLayout()
		{
			std::optional<std::string> error;
			auto get = [&](const auto& value) {
				auto got = value.Get();
				if (!got && !error)
					error = got.error();
				return got ? *got : std::remove_cvref_t<decltype(*got)>{};
			};
			Layout layout{
				.mindistObjects = {get(sites::MindistFirstObject), get(sites::MindistSecondObject)},
				.mindistStamp = get(sites::MindistStamp),
				.objectEnvironment = get(sites::IvpObjectEnvironment),
				.objectCore = get(sites::IvpObjectCore),
				.environmentTimeCode = get(sites::IvpEnvironmentTimeCode),
				.coreOrigin = get(sites::IvpCoreOrigin),
				.corePosition = get(sites::IvpCorePosition),
				.cacheCorePosition = get(sites::CacheCorePosition),
				.cacheObjectOrigin = get(sites::CacheObjectOrigin),
				.cacheReferences = get(sites::CacheReferences),
			};
			if (error)
				return std::unexpected(*error);
			return layout;
		}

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
			Layout layout;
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
			const Layout& layout = state.layout;
			void* objects[2] = {Field<void*>(mindist, layout.mindistObjects[0]), Field<void*>(mindist, layout.mindistObjects[1])};
			if (!objects[0] || !objects[1])
				return original(mindist);

			// already done this PSI
			void* environment = Field<void*>(objects[0], layout.objectEnvironment);
			if (Field<int>(mindist, layout.mindistStamp) == Field<int>(environment, layout.environmentTimeCode))
				return original(mindist);

			void* cores[2] = {Field<void*>(objects[0], layout.objectCore), Field<void*>(objects[1], layout.objectCore)};
			if (!cores[0] || !cores[1])
				return original(mindist);

			const double* far = nullptr;
			for (void* core : cores)
			{
				auto position = reinterpret_cast<const double*>(At(core, layout.corePosition));
				if (!far && IsFarIvp(position))
					far = position;
			}
			if (!far)
				return original(mindist);
			std::array<double, 3> shift = {far[0], far[1], far[2]};

			thread_local std::vector<Saved> saved;
			saved.clear();
			// brought up to date the way the search would, so it doesn't redo it from shifted cores. Held until the search is
			// done: with the pool full an unreferenced cache object goes to another body, and the search would make a new one
			// from the shifted cores
			void* caches[2] = {state.getCacheObject(objects[0]), state.getCacheObject(objects[1])};
			for (int i = 0; i < 2; ++i)
			{
				Save(saved, caches[i], layout.cacheCorePosition);
				Save(saved, caches[i], layout.cacheObjectOrigin);
				Save(saved, cores[i], layout.corePosition);
				Save(saved, cores[i], layout.coreOrigin);
			}

			for (const Saved& s : saved)
			{
				for (int k = 0; k < 3; ++k)
					s.at[k] = s.value[k] - shift[k];
			}

			int result = original(mindist);

			for (const Saved& s : saved)
				std::copy(s.value.begin(), s.value.end(), s.at);
			for (void* cache : caches)
				--*reinterpret_cast<int*>(At(cache, layout.cacheReferences));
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
		auto recalc = sites::MindistRecalc.Resolve(image);
		if (!recalc)
			return std::unexpected(recalc.error());
		auto recalcExact = sites::MindistRecalcExact.Resolve(image);
		if (!recalcExact)
			return std::unexpected(recalcExact.error());
		auto getCacheObject = sites::GetCacheObject.Resolve(image);
		if (!getCacheObject)
			return std::unexpected(getCacheObject.error());
		if (auto refresh = sites::MindistCacheRefresh.Resolve(image); !refresh)
			return std::unexpected(refresh.error());
		if (auto origins = sites::MindistCoreOrigins.Resolve(image); !origins)
			return std::unexpected(origins.error());

		return MindistSites{.recalc = recalc->Address(), .recalcExact = recalcExact->Address(), .getCacheObject = getCacheObject->Address()};
	}

	std::expected<void, std::string> MindistPrecisionPatch::Apply(const ModuleImage& image)
	{
		auto found = MindistSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto layout = LoadLayout();
		if (!layout)
			return std::unexpected(layout.error());
		auto& state = Installed();
		state.emplace();
		state->sites = *found;
		state->getCacheObject = reinterpret_cast<GetCacheObjectFn>(found->getCacheObject);
		state->layout = *layout;

		for (auto hooked : {
				 Hook(*state, found->recalc, &RecalcHook, state->recalc),
				 Hook(*state, found->recalcExact, &RecalcExactHook, state->recalcExact),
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
