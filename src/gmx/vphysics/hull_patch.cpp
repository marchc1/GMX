#include "gmx/vphysics/hull_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/math/vector.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"

#include <climits>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>

namespace gmx::vphysics
{
	namespace
	{
		// IVP_Core::beam (sub_18009A870 in 2026.09.17), through the time lookup at environment + 0x188
		constexpr const char* CoreBeamPattern =
			"48 8B C4 48 89 58 10 48 89 70 18 57 41 54 41 55 41 56 41 57 48 81 EC A0 00 00 00 4C 8B 71 10 48 8B F2 "
			"0F 29 70 C8 4C 8B F9 0F 29 78 B8 49 8B CE 44 0F 29 40 A8 45 8B E9 49 8B 96 88 01 00 00 49 8B F8 "
			"F2 41 0F 10 B6 88 01 00 00 E8";

		// The per-PSI hull manager update over a list of hulls (sub_18009A690), count at +2 and array at +8
		constexpr const char* HullUpdatePattern =
			"48 89 5C 24 20 41 54 41 56 41 57 48 83 EC 40 0F B7 42 02 4C 8D 7A 08 0F 29 7C 24 20 4C 8B F1 "
			"F2 0F 10 3D ?? ?? ?? ?? 48 89 6C 24 60 48 8D 68 FF 44 8D 60 FF 48 83 FD 01 0F 8E";

		// IVP_Core
		constexpr std::ptrdiff_t CoreObjectCount = 0x6A;
		constexpr std::ptrdiff_t CoreObjects = 0x70;
		constexpr std::ptrdiff_t CorePosition = 0x150;

		// IVP_Real_Object
		constexpr std::ptrdiff_t ObjectHull = 0x80;

		// IVP_Hull_Manager
		constexpr std::ptrdiff_t HullAccumulated = 0x18;
		constexpr std::ptrdiff_t HullResetTime = 0x1C;
		/// The synapse list's smallest value, and its first entry (none: 0xFFFF)
		constexpr std::ptrdiff_t HullMinimum = 0x30;
		constexpr std::ptrdiff_t HullFirst = 0x38;
		constexpr std::uint32_t NoSynapse = 0xFFFF;
		/// IVP_U_MINLIST_MAXVALUE, what an empty list reports
		constexpr float EmptyMinimum = 1.0e10f;

		// the list sub_18009A690 walks
		constexpr std::ptrdiff_t HullListCount = 0x2;
		constexpr std::ptrdiff_t HullListArray = 0x8;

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

		/// IVP's reset takes what the hull has moved off every value, the empty list's 1e10 included. Over 1e10 m in
		/// all, that falls below the hull's total and IVP looks for an event in a list with nothing in it
		void KeepEmptyMinimum(void* hull)
		{
			if (ReadAt<std::uint32_t>(Address(hull, HullFirst)) != NoSynapse)
				return;
			std::memcpy(reinterpret_cast<void*>(Address(hull, HullMinimum)), &EmptyMinimum, sizeof(EmptyMinimum));
		}

		/// Makes IVP's own "reset due" check pass the next time it looks
		void ResetIfNeeded(void* hull, double extra)
		{
			KeepEmptyMinimum(hull);
			auto accumulated = ReadAt<float>(Address(hull, HullAccumulated));
			if (!NeedsHullReset(accumulated, extra))
				return;

			int due = INT_MIN;
			std::memcpy(reinterpret_cast<void*>(Address(hull, HullResetTime)), &due, sizeof(due));
		}

		void Beam(void* core, const double* rotation, const double* position, int optimize, double jump)
		{
			auto count = ReadAt<std::uint16_t>(Address(core, CoreObjectCount));
			auto objects = ReadAt<void* const*>(Address(core, CoreObjects));
			for (std::uint16_t i = 0; i < count; ++i)
				ResetIfNeeded(reinterpret_cast<void*>(Address(objects[i], ObjectHull)), jump);

			Installed()->originalCoreBeam(core, rotation, position, optimize);
			for (std::uint16_t i = 0; i < count; ++i)
				KeepEmptyMinimum(reinterpret_cast<void*>(Address(objects[i], ObjectHull)));
		}

		void CoreBeamHook(void* core, const double* rotation, const double* position, int optimize)
		{
			auto current = ReadAt<math::Vector3d>(Address(core, CorePosition));
			math::Vector3d target{position[0], position[1], position[2]};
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
			auto count = ReadAt<std::uint16_t>(Address(hulls, HullListCount));
			auto entries = ReadAt<void* const*>(Address(hulls, HullListArray));
			for (std::uint16_t i = 0; i < count; ++i)
				ResetIfNeeded(entries[i], 0.0);

			Installed()->originalHullUpdate(environment, hulls);
			for (std::uint16_t i = 0; i < count; ++i)
				KeepEmptyMinimum(entries[i]);
		}

		std::expected<std::uintptr_t, std::string> FindUnique(const ModuleImage& image, const char* pattern, const char* what)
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
		std::expected<Detour, std::string> Hook(std::uintptr_t target, Fn hook)
		{
			return Detour::Create(reinterpret_cast<void*>(target), reinterpret_cast<void*>(hook));
		}
	}

	std::expected<HullPatchSites, std::string> HullPatchSites::Locate(const ModuleImage& image)
	{
		auto coreBeam = FindUnique(image, CoreBeamPattern, "IVP_Core beam");
		if (!coreBeam)
			return std::unexpected(coreBeam.error());

		auto hullUpdate = FindUnique(image, HullUpdatePattern, "IVP hull manager update");
		if (!hullUpdate)
			return std::unexpected(hullUpdate.error());

		return HullPatchSites{.coreBeam = *coreBeam, .hullUpdate = *hullUpdate};
	}

	std::expected<void, std::string> HullPrecisionPatch::Apply(const ModuleImage& image)
	{
		auto sites = HullPatchSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto coreBeam = Hook(sites->coreBeam, &CoreBeamHook);
		if (!coreBeam)
			return std::unexpected(coreBeam.error());

		auto hullUpdate = Hook(sites->hullUpdate, &HullUpdateHook);
		if (!hullUpdate)
			return std::unexpected(hullUpdate.error());

		auto& hooks = Installed();
		hooks.emplace(Hooks{.coreBeam = std::move(*coreBeam), .hullUpdate = std::move(*hullUpdate)});
		hooks->originalCoreBeam = hooks->coreBeam.Original<CoreBeamFn>();
		hooks->originalHullUpdate = hooks->hullUpdate.Original<HullUpdateFn>();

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
