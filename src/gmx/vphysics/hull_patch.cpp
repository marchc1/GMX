#include "gmx/vphysics/hull_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/math/vector.h"
#include "gmx/memory/code.h"
#include "gmx/vphysics/hull_sites.h"
#include "gmx/vphysics/ivp_sites.h"

#include <climits>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <type_traits>

namespace gmx::vphysics
{
	namespace
	{
		/// What a hull's synapse list's first entry is with none
		constexpr std::uint32_t NoSynapse = 0xFFFF;
		/// IVP_U_MINLIST_MAXVALUE, what an empty list reports
		constexpr float EmptyMinimum = 1.0e10f;

		/// The IVP fields the hooks read, from sites::
		struct Layout
		{
			std::ptrdiff_t coreObjectCount = 0;
			std::ptrdiff_t coreObjects = 0;
			std::ptrdiff_t corePosition = 0;
			std::ptrdiff_t objectHull = 0;
			std::ptrdiff_t hullAccumulated = 0;
			std::ptrdiff_t hullResetTime = 0;
			std::ptrdiff_t hullMinimum = 0;
			std::ptrdiff_t hullFirst = 0;
			std::ptrdiff_t listCount = 0;
			std::ptrdiff_t listArray = 0;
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
				.coreObjectCount = get(sites::IvpCoreObjectCount),
				.coreObjects = get(sites::IvpCoreObjects),
				.corePosition = get(sites::IvpCorePosition),
				.objectHull = get(sites::IvpObjectHull),
				.hullAccumulated = get(sites::HullAccumulated),
				.hullResetTime = get(sites::HullResetTime),
				.hullMinimum = get(sites::HullMinimum),
				.hullFirst = get(sites::HullFirst),
				.listCount = get(sites::HullListCount),
				.listArray = get(sites::HullListArray),
			};
			if (error)
				return std::unexpected(*error);
			return layout;
		}

		/// Metres. IVP's empty hull list reports 1e10 as its minimum
		constexpr double MaxBeamStep = 1.0e9;

		using CoreBeamFn = void (*)(void* core, const double* rotation, const double* position, int optimize);
		using HullUpdateFn = void (*)(void* environment, void* hulls);

		struct Hooks
		{
			Detour coreBeam;
			Detour hullUpdate;
			CoreBeamFn originalCoreBeam = nullptr;
			HullUpdateFn originalHullUpdate = nullptr;
			Layout layout;
		};

		std::optional<Hooks>& Installed()
		{
			static std::optional<Hooks> hooks;
			return hooks;
		}

		std::uintptr_t Address(const void* base, std::ptrdiff_t offset)
		{
			return reinterpret_cast<std::uintptr_t>(base) + offset;
		}

		bool Finite(const math::Vector3d& v)
		{
			return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
		}

		/// IVP's reset takes what the hull has moved off every value, the empty list's 1e10 included. Over 1e10 m in
		/// all, that falls below the hull's total and IVP looks for an event in a list with nothing in it
		void KeepEmptyMinimum(const Layout& layout, void* hull)
		{
			if (ReadAt<std::uint32_t>(Address(hull, layout.hullFirst)) != NoSynapse)
				return;
			std::memcpy(reinterpret_cast<void*>(Address(hull, layout.hullMinimum)), &EmptyMinimum, sizeof(EmptyMinimum));
		}

		/// Makes IVP's own "reset due" check pass the next time it looks
		void ResetIfNeeded(const Layout& layout, void* hull, double extra)
		{
			KeepEmptyMinimum(layout, hull);
			auto accumulated = ReadAt<float>(Address(hull, layout.hullAccumulated));
			// a NaN total fails every "event due" compare, and with no synapses IVP then reads entry 0xFFFF
			if (!std::isfinite(accumulated))
			{
				accumulated = 0.0f;
				std::memcpy(reinterpret_cast<void*>(Address(hull, layout.hullAccumulated)), &accumulated, sizeof(accumulated));
			}
			if (!NeedsHullReset(accumulated, extra))
				return;

			int due = INT_MIN;
			std::memcpy(reinterpret_cast<void*>(Address(hull, layout.hullResetTime)), &due, sizeof(due));
		}

		void Beam(void* core, const double* rotation, const double* position, int optimize, double jump)
		{
			const auto& layout = Installed()->layout;
			auto count = ReadAt<std::uint16_t>(Address(core, layout.coreObjectCount));
			auto objects = ReadAt<void* const*>(Address(core, layout.coreObjects));
			for (std::uint16_t i = 0; i < count; ++i)
				ResetIfNeeded(layout, reinterpret_cast<void*>(Address(objects[i], layout.objectHull)), jump);

			Installed()->originalCoreBeam(core, rotation, position, optimize);
			for (std::uint16_t i = 0; i < count; ++i)
				KeepEmptyMinimum(layout, reinterpret_cast<void*>(Address(objects[i], layout.objectHull)));
		}

		void CoreBeamHook(void* core, const double* rotation, const double* position, int optimize)
		{
			auto stored = Address(core, Installed()->layout.corePosition);
			auto current = ReadAt<math::Vector3d>(stored);
			math::Vector3d target{position[0], position[1], position[2]};
			// GMod's crazy physics check moves a body that's gone NaN. Its move would be NaN too
			if (!Finite(current) && Finite(target))
			{
				std::memcpy(reinterpret_cast<void*>(stored), position, sizeof(double) * 3);
				current = target;
			}
			double jump = math::Distance(current, target);

			// a longer jump would put the hull total past IVP's "no events" sentinel in one go
			int steps = static_cast<int>(std::ceil(jump / MaxBeamStep));
			for (int step = 1; step < steps; ++step)
			{
				auto through = current + (target - current) * (static_cast<double>(step) / steps);
				double at[3] = {through.x, through.y, through.z};
				Beam(core, rotation, at, optimize, jump / steps);
			}
			Beam(core, rotation, position, optimize, steps > 1 ? jump / steps : jump);
		}

		void HullUpdateHook(void* environment, void* hulls)
		{
			const auto& layout = Installed()->layout;
			auto count = ReadAt<std::uint16_t>(Address(hulls, layout.listCount));
			auto entries = ReadAt<void* const*>(Address(hulls, layout.listArray));
			for (std::uint16_t i = 0; i < count; ++i)
				ResetIfNeeded(layout, entries[i], 0.0);

			Installed()->originalHullUpdate(environment, hulls);
			for (std::uint16_t i = 0; i < count; ++i)
				KeepEmptyMinimum(layout, entries[i]);
		}

		template <class Fn>
		std::expected<Detour, std::string> Hook(std::uintptr_t target, Fn hook)
		{
			return Detour::Create(reinterpret_cast<void*>(target), reinterpret_cast<void*>(hook));
		}
	}

	std::expected<HullPatchSites, std::string> HullPatchSites::Locate(const ModuleImage& image)
	{
		auto coreBeam = sites::CoreBeam.Resolve(image);
		if (!coreBeam)
			return std::unexpected(coreBeam.error());

		auto hullUpdate = sites::HullUpdate.Resolve(image);
		if (!hullUpdate)
			return std::unexpected(hullUpdate.error());

		return HullPatchSites{.coreBeam = coreBeam->Address(), .hullUpdate = hullUpdate->Address()};
	}

	std::expected<void, std::string> HullPrecisionPatch::Apply(const ModuleImage& image)
	{
		auto found = HullPatchSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto layout = LoadLayout();
		if (!layout)
			return std::unexpected(layout.error());

		auto coreBeam = Hook(found->coreBeam, &CoreBeamHook);
		if (!coreBeam)
			return std::unexpected(coreBeam.error());

		auto hullUpdate = Hook(found->hullUpdate, &HullUpdateHook);
		if (!hullUpdate)
			return std::unexpected(hullUpdate.error());

		auto& hooks = Installed();
		hooks.emplace(Hooks{.coreBeam = std::move(*coreBeam), .hullUpdate = std::move(*hullUpdate)});
		hooks->originalCoreBeam = hooks->coreBeam.Original<CoreBeamFn>();
		hooks->originalHullUpdate = hooks->hullUpdate.Original<HullUpdateFn>();
		hooks->layout = *layout;

		for (Detour* detour : {&hooks->coreBeam, &hooks->hullUpdate})
		{
			if (auto enabled = detour->Enable(); !enabled)
			{
				hooks.reset();
				return std::unexpected(enabled.error());
			}
		}
		return {};
	}
}
