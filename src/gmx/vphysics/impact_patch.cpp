#include "gmx/vphysics/impact_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/vphysics/fast_impact.h"
#include "gmx/vphysics/impact_sites.h"
#include "gmx/vphysics/ivp_sites.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <type_traits>

namespace gmx::vphysics
{
	namespace
	{
		/// The IVP_Impact_Solver and IVP_Core fields the hook reads, from sites::
		struct Layout
		{
			std::ptrdiff_t elasticity = 0;
			std::ptrdiff_t bodies = 0;
			std::ptrdiff_t normal = 0;
			std::ptrdiff_t coreFlags = 0;
			std::uint16_t coreUnmovable = 0;
			std::ptrdiff_t coreRadius = 0;
			std::ptrdiff_t coreEnvironment = 0;
			std::ptrdiff_t coreInverseMass = 0;
			std::ptrdiff_t corePendingAngular = 0;
			std::ptrdiff_t corePendingLinear = 0;
			std::ptrdiff_t coreAngular = 0;
			std::ptrdiff_t coreLinear = 0;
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
				.elasticity = get(sites::ImpactElasticity),
				.bodies = get(sites::ImpactBodies),
				.normal = get(sites::ImpactNormal),
				.coreFlags = get(sites::IvpCoreFlags),
				.coreUnmovable = get(sites::IvpCoreUnmovable),
				.coreRadius = get(sites::IvpCoreRadius),
				.coreEnvironment = get(sites::IvpCoreEnvironment),
				.coreInverseMass = get(sites::IvpCoreInverseMass),
				.corePendingAngular = get(sites::IvpCorePendingAngular),
				.corePendingLinear = get(sites::IvpCorePendingLinear),
				.coreAngular = get(sites::IvpCoreRotationSpeed),
				.coreLinear = get(sites::IvpCoreSpeed),
			};
			if (error)
				return std::unexpected(*error);
			return layout;
		}

		using SolveImpactFn = void (*)(void* state, void** movedBodies, int checkSeparation, int impactCount, float margin);

		struct Hook
		{
			Detour detour;
			SolveImpactFn original = nullptr;
			std::ptrdiff_t psiTimeOffset = 0;
			Layout layout;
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

		ImpactBody ReadBody(const Layout& layout, void* core)
		{
			auto address = reinterpret_cast<std::uintptr_t>(core);
			return {
				.linear = ReadVector(core, layout.coreLinear) + ReadVector(core, layout.corePendingLinear),
				.angular = ReadVector(core, layout.coreAngular) + ReadVector(core, layout.corePendingAngular),
				.inverseMass = ReadAt<float>(address + layout.coreInverseMass),
				.radius = ReadAt<float>(address + layout.coreRadius),
				.movable = (ReadAt<std::uint16_t>(address + layout.coreFlags) & layout.coreUnmovable) == 0,
			};
		}

		void WriteBody(const Layout& layout, void* core, const ImpactVelocities& velocities)
		{
			WriteVector(core, layout.coreLinear, velocities.linear - ReadVector(core, layout.corePendingLinear));
			WriteVector(core, layout.coreAngular, velocities.angular - ReadVector(core, layout.corePendingAngular));
		}

		/// The same speed ratio IVP's solver aims for on this impact
		double Restitution(const Layout& layout, void* state, int impactCount)
		{
			double energy = ReadAt<float>(reinterpret_cast<std::uintptr_t>(At(state, layout.elasticity)));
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
			const Layout& layout = hook.layout;

			std::array<void*, 2> cores = {
				ReadAt<void*>(reinterpret_cast<std::uintptr_t>(At(state, layout.bodies))),
				ReadAt<void*>(reinterpret_cast<std::uintptr_t>(At(state, layout.bodies + 8))),
			};
			std::array<ImpactBody, 2> before = {ReadBody(layout, cores[0]), ReadBody(layout, cores[1])};

			hook.original(state, movedBodies, checkSeparation, impactCount, margin);

			auto normal = ReadVector(ReadAt<void*>(reinterpret_cast<std::uintptr_t>(At(state, layout.normal))), 0);
			if (!Plausible(normal))
				return;

			void* environment = ReadAt<void*>(reinterpret_cast<std::uintptr_t>(At(cores[0], layout.coreEnvironment)));
			double psiSeconds = ReadAt<double>(reinterpret_cast<std::uintptr_t>(At(environment, hook.psiTimeOffset)));

			std::array<ImpactBody, 2> after = {ReadBody(layout, cores[0]), ReadBody(layout, cores[1])};
			auto corrected = CorrectFastApproach(before, after, normal, Restitution(layout, state, impactCount), psiSeconds);
			if (!corrected)
				return;

			for (int side = 0; side < 2; ++side)
			{
				if (after[side].movable)
					WriteBody(layout, cores[side], (*corrected)[side]);
			}
		}
	}

	std::expected<FastImpactSites, std::string> FastImpactSites::Locate(const ModuleImage& image)
	{
		auto solveImpact = sites::SolveImpact.Resolve(image);
		if (!solveImpact)
			return std::unexpected(solveImpact.error());

		auto psiTime = sites::PsiTime.Resolve(image);
		if (!psiTime)
			return std::unexpected(psiTime.error());
		auto psiTimeOffset = psiTime->Capture<std::ptrdiff_t>("psiTime");
		if (!psiTimeOffset)
			return std::unexpected(psiTimeOffset.error());

		return FastImpactSites{.solveImpact = solveImpact->Address(), .psiTimeOffset = *psiTimeOffset};
	}

	std::expected<void, std::string> FastImpactPatch::Apply(const ModuleImage& image)
	{
		auto found = FastImpactSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto layout = LoadLayout();
		if (!layout)
			return std::unexpected(layout.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(found->solveImpact), reinterpret_cast<void*>(&SolveImpactHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto& hook = Installed();
		hook.emplace(Hook{
			.detour = std::move(*detour),
			.psiTimeOffset = found->psiTimeOffset,
			.layout = *layout,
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
