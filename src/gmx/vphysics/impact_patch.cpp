#include "gmx/vphysics/impact_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/vphysics/fast_impact.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>

namespace gmx::vphysics
{
	namespace
	{
		// IVP_Impact_Solver::do_impact (sub_18008E290 in 2026.09.17)
		// The struct offsets in here are left literal on purpose. If the layout moves, this stops matching
		constexpr const char* SolveImpactPattern =
			"48 8B C4 44 89 48 20 48 89 50 10 55 53 56 57 48 8D 68 A9 48 81 EC A8 00 00 00 F3 0F 10 15 ?? ?? ?? ?? "
			"48 8B D9 4C 89 60 08 0F 28 CA F3 0F 5C 89 30 01 00 00 4C 89 68 D8 4C 89 70 D0 4C 89 78 C8 "
			"0F 29 70 B8 0F 29 78 A8 44 0F 29 40 98 44 0F 29 48 88 66 41 0F 6E C1 0F 5B C0 F3 0F 59 05 ?? ?? ?? ?? "
			"F3 0F 58 C2 F3 0F 5E C8 F3 0F 10 45 7F F3 0F 58 05 ?? ?? ?? ?? 44 89 41 18 F3 0F 5C D1 "
			"F3 0F 59 05 ?? ?? ?? ?? 44 0F 5A CA F3 0F 11 01 48 8B 81 10 01 00 00 48 89 02 48 8B 81 18 01 00 00 "
			"48 89 42 08 48 8B 81 10 01 00 00 48 8B 48 10 FF 81 94 00 00 00 48 8B 8B 10 01 00 00 48 8D 81 90 "
			"00 00 00 48 89 43 30 48 8B 83 18 01 00 00 48 05 90 00 00 00 48 89 43 38 F3 0F 10 81 34 01 00 00 "
			"F3 0F 58 81 14 01 00 00 F3 0F 10 89 38 01 00 00 F3 0F 58 89 18 01 00 00 0F 5A D0 F3 0F 10 81 30 "
			"01 00 00 F3 0F 58 81 10 01 00 00 0F 5A D9 F3 0F 11 43 40 66 0F 5A C2 F3 0F 11 43 44 66 0F 5A C3 "
			"F3 0F 11 43 48 48 8B 83 10 01 00 00 F3 0F 10 80 44 01 00 00 F3 0F 58 80 24 01 00 00";

		// The penetration callback reads the PSI length out of IVP_Environment
		constexpr const char* PsiTimePattern =
			"48 8B 45 30 48 8B CE 48 89 9C 24 ?? ?? ?? ?? 48 89 BC 24 ?? ?? ?? ?? 0F 29 74 24 40 F2 0F 10 B0";
		constexpr std::size_t PsiTimeOffset = 32;

		// IVP_Impact_Solver
		constexpr std::ptrdiff_t StateElasticity = 0x130;
		constexpr std::ptrdiff_t StateBodies = 0x110;
		constexpr std::ptrdiff_t StateNormal = 0x140;

		// IVP_Core
		constexpr std::ptrdiff_t CoreFlags = 0x0;
		constexpr std::uint16_t CoreUnmovable = 0x2;
		constexpr std::ptrdiff_t CoreRadius = 0x4;
		constexpr std::ptrdiff_t CoreEnvironment = 0x10;
		constexpr std::ptrdiff_t CoreInverseMass = 0x4C;
		constexpr std::ptrdiff_t CorePendingAngular = 0x110;
		constexpr std::ptrdiff_t CorePendingLinear = 0x120;
		constexpr std::ptrdiff_t CoreAngular = 0x130;
		constexpr std::ptrdiff_t CoreLinear = 0x140;

		using SolveImpactFn = void (*)(void* state, void** movedBodies, int checkSeparation, int impactCount, float margin);

		struct Hook
		{
			Detour detour;
			SolveImpactFn original = nullptr;
			std::ptrdiff_t psiTimeOffset = 0;
		};

		std::optional<Hook>& Installed()
		{
			static std::optional<Hook> hook;
			return hook;
		}

		std::byte* At(void* base, std::ptrdiff_t offset)
		{
			return static_cast<std::byte*>(base) + offset;
		}

		math::Vector3d ReadVector(void* base, std::ptrdiff_t offset)
		{
			auto v = ReadAt<math::Vector3f>(reinterpret_cast<std::uintptr_t>(At(base, offset)));
			return math::Vector3d(v);
		}

		void WriteVector(void* base, std::ptrdiff_t offset, const math::Vector3d& v)
		{
			auto f = v.ToFloat();
			std::memcpy(At(base, offset), &f, sizeof(f));
		}

		ImpactBody ReadBody(void* core)
		{
			auto address = reinterpret_cast<std::uintptr_t>(core);
			return {
				.linear = ReadVector(core, CoreLinear) + ReadVector(core, CorePendingLinear),
				.angular = ReadVector(core, CoreAngular) + ReadVector(core, CorePendingAngular),
				.inverseMass = ReadAt<float>(address + CoreInverseMass),
				.radius = ReadAt<float>(address + CoreRadius),
				.movable = (ReadAt<std::uint16_t>(address + CoreFlags) & CoreUnmovable) == 0,
			};
		}

		void WriteBody(void* core, const ImpactVelocities& velocities)
		{
			WriteVector(core, CoreLinear, velocities.linear - ReadVector(core, CorePendingLinear));
			WriteVector(core, CoreAngular, velocities.angular - ReadVector(core, CorePendingAngular));
		}

		/// The same speed ratio IVP's solver aims for on this impact
		double Restitution(void* state, int impactCount)
		{
			double energy = ReadAt<float>(reinterpret_cast<std::uintptr_t>(At(state, StateElasticity)));
			double ratio = 1.0 - (1.0 - energy) / (impactCount * 0.5 + 1.0);
			return std::sqrt(std::max(ratio, 0.0));
		}

		bool Plausible(const math::Vector3d& normal)
		{
			double length = math::Length(normal);
			return std::isfinite(length) && std::abs(length - 1.0) < 0.01;
		}

		void SolveImpactHook(void* state, void** movedBodies, int checkSeparation, int impactCount, float margin)
		{
			const Hook& hook = *Installed();

			std::array<void*, 2> cores = {
				ReadAt<void*>(reinterpret_cast<std::uintptr_t>(At(state, StateBodies))),
				ReadAt<void*>(reinterpret_cast<std::uintptr_t>(At(state, StateBodies + 8))),
			};
			std::array<ImpactBody, 2> before = {ReadBody(cores[0]), ReadBody(cores[1])};

			hook.original(state, movedBodies, checkSeparation, impactCount, margin);

			auto normal = ReadVector(ReadAt<void*>(reinterpret_cast<std::uintptr_t>(At(state, StateNormal))), 0);
			if (!Plausible(normal))
				return;

			void* environment = ReadAt<void*>(reinterpret_cast<std::uintptr_t>(At(cores[0], CoreEnvironment)));
			double psiSeconds = ReadAt<double>(reinterpret_cast<std::uintptr_t>(At(environment, hook.psiTimeOffset)));

			std::array<ImpactBody, 2> after = {ReadBody(cores[0]), ReadBody(cores[1])};
			auto corrected = CorrectFastApproach(before, after, normal, Restitution(state, impactCount), psiSeconds);
			if (!corrected)
				return;

			for (int side = 0; side < 2; ++side)
			{
				if (after[side].movable)
					WriteBody(cores[side], (*corrected)[side]);
			}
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
	}

	std::expected<FastImpactSites, std::string> FastImpactSites::Locate(const ModuleImage& image)
	{
		auto solveImpact = FindUnique(image, SolveImpactPattern, "IVP_Impact_Solver::do_impact");
		if (!solveImpact)
			return std::unexpected(solveImpact.error());

		auto psiTime = FindUnique(image, PsiTimePattern, "IVP_Environment delta_PSI_time");
		if (!psiTime)
			return std::unexpected(psiTime.error());

		return FastImpactSites{.solveImpact = *solveImpact, .psiTimeOffset = ReadAt<std::int32_t>(*psiTime + PsiTimeOffset)};
	}

	std::expected<void, std::string> FastImpactPatch::Apply(const ModuleImage& image)
	{
		auto sites = FastImpactSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(sites->solveImpact), reinterpret_cast<void*>(&SolveImpactHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto& hook = Installed();
		hook.emplace(Hook{
			.detour = std::move(*detour),
			.psiTimeOffset = sites->psiTimeOffset,
		});
		hook->original = hook->detour.Original<SolveImpactFn>();

		if (auto enabled = hook->detour.Enable(); !enabled)
		{
			hook.reset();
			return std::unexpected(enabled.error());
		}
		return {};
	}
}
