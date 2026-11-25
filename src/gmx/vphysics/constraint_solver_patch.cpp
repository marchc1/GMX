#include "gmx/vphysics/constraint_solver_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		// hk_Local_Constraint_System::apply_effector_PSI (sub_18003C780 in 2026.09.17), through its first field read
		constexpr const char* SolvePattern =
			"40 55 53 41 55 48 8D AC 24 ?? ?? ?? ?? B8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 2B E0 80 79 ?? 00 48 8B D9";

		// Its penetration push walking the bodies: the count, then the array
		constexpr const char* BodiesPattern =
			"0F B7 53 ?? 48 83 EA 01 0F 28 D0 41 0F 28 CA F2 0F 58 D2 F2 41 0F 59 D0 78 ?? 48 8B 43 ?? 4C 8D 04 D0";
		constexpr std::size_t BodyCountField = 3;
		constexpr std::size_t BodiesField = 29;

		// Then a pair's cores and their origins (IVP_Core m_world_f_core_last_psi.vv)
		constexpr const char* CoresPattern =
			"4C 8B BA ?? ?? ?? ?? 4C 8B 2C C1 48 8D 4C 24 ?? 4D 8B B5 ?? ?? ?? ?? F2 41 0F 10 86 ?? ?? ?? ?? F2 41 0F 5C 87";
		constexpr std::size_t CoreField = 3;
		constexpr std::size_t SecondCoreField = 19;
		constexpr std::size_t CoreOriginField = 28;

		constexpr std::size_t SolveReach = 0x500;

		using SolveFn = void (*)(void* system, void* info, void* unused);
		using Origin = std::array<double, 3>;

		struct SavedOrigin
		{
			Origin* origin;
			Origin value;
		};

		struct State
		{
			ConstraintSolverSites sites;
			std::optional<Detour> detour;
			SolveFn original = nullptr;
		};

		std::optional<State>& Installed()
		{
			static std::optional<State> state;
			return state;
		}

		bool IsFar(const Origin& origin)
		{
			return std::ranges::any_of(origin, [](double v) { return std::abs(v) > FarConstraintDistance; });
		}

		template <class T>
		T Field(const void* base, std::ptrdiff_t offset)
		{
			return ReadAt<T>(reinterpret_cast<std::uintptr_t>(base) + offset);
		}

		/// Every distinct core origin in the system, and the first far one
		std::optional<Origin> Collect(const ConstraintSolverSites& sites, void* system, std::vector<SavedOrigin>& saved)
		{
			std::optional<Origin> far;
			auto count = Field<std::uint16_t>(system, sites.bodyCountOffset);
			auto bodies = Field<void**>(system, sites.bodiesOffset);
			for (std::uint16_t i = 0; i < count; ++i)
			{
				void* core = bodies[i] ? Field<void*>(bodies[i], sites.coreOffset) : nullptr;
				if (!core)
					continue;

				auto origin = reinterpret_cast<Origin*>(reinterpret_cast<std::uintptr_t>(core) + sites.coreOriginOffset);
				if (std::ranges::any_of(saved, [&](const SavedOrigin& s) { return s.origin == origin; }))
					continue;

				saved.push_back({origin, *origin});
				if (!far && IsFar(*origin))
					far = *origin;
			}
			return far;
		}

		void SolveHook(void* system, void* info, void* unused)
		{
			const State& state = *Installed();
			thread_local std::vector<SavedOrigin> saved;
			saved.clear();

			auto shift = Collect(state.sites, system, saved);
			if (!shift)
				return state.original(system, info, unused);

			for (const SavedOrigin& s : saved)
				*s.origin = {s.value[0] - (*shift)[0], s.value[1] - (*shift)[1], s.value[2] - (*shift)[2]};

			state.original(system, info, unused);

			for (const SavedOrigin& s : saved)
				*s.origin = s.value;
		}

		std::expected<std::uintptr_t, std::string> FindIn(std::span<const std::byte> code, const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", what, signature.error()));
			auto offset = signature->FindUnique(code);
			if (!offset)
				return std::unexpected(std::format("{}: {}", what, offset.error()));
			return reinterpret_cast<std::uintptr_t>(code.data()) + *offset;
		}
	}

	std::expected<ConstraintSolverSites, std::string> ConstraintSolverSites::Locate(const ModuleImage& image)
	{
		auto solve = FindIn(image.code, SolvePattern, "hk_Local_Constraint_System solve");
		if (!solve)
			return std::unexpected(solve.error());

		auto codeEnd = reinterpret_cast<std::uintptr_t>(image.code.data() + image.code.size());
		std::span<const std::byte> body{reinterpret_cast<const std::byte*>(*solve), std::min<std::size_t>(SolveReach, codeEnd - *solve)};

		auto bodies = FindIn(body, BodiesPattern, "constraint system bodies");
		if (!bodies)
			return std::unexpected(bodies.error());
		auto cores = FindIn(body, CoresPattern, "constraint system cores");
		if (!cores)
			return std::unexpected(cores.error());

		ConstraintSolverSites sites{
			.solve = *solve,
			.bodiesOffset = ReadAt<std::uint8_t>(*bodies + BodiesField),
			.bodyCountOffset = ReadAt<std::uint8_t>(*bodies + BodyCountField),
			.coreOffset = ReadAt<std::int32_t>(*cores + CoreField),
			.coreOriginOffset = ReadAt<std::int32_t>(*cores + CoreOriginField),
		};
		if (ReadAt<std::int32_t>(*cores + SecondCoreField) != sites.coreOffset)
			return std::unexpected("constraint system solve reads two different core offsets");
		return sites;
	}

	std::expected<void, std::string> ConstraintSolverPatch::Apply(const ModuleImage& image)
	{
		auto sites = ConstraintSolverSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(sites->solve), reinterpret_cast<void*>(&SolveHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto& state = Installed();
		state.emplace();
		state->sites = *sites;
		state->detour.emplace(std::move(*detour));
		state->original = state->detour->Original<SolveFn>();

		if (auto enabled = state->detour->Enable(); !enabled)
		{
			state.reset();
			return std::unexpected(enabled.error());
		}
		return {};
	}
}
