#include "gmx/vphysics/constraint_solver_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/vphysics/constraint_solver_sites.h"
#include "gmx/vphysics/ivp.h"
#include "gmx/vphysics/ivp_sites.h"
#include "gmx/vphysics/pulley_points.h"
#include "gmx/vphysics/pulley_sites.h"
#include "gmx/vphysics/vphysics_binary_sites.h"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <span>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		constexpr std::size_t SolveReach = 0x500;

		using SolveFn = void (*)(void* system, void* info, void* unused);
		using Origin = std::array<double, 3>;

		struct SavedOrigin
		{
			Origin* origin;
			Origin value;
		};

		using Floats = std::array<float, 3>;

		struct SavedFloats
		{
			Floats* at;
			Floats value;
		};

		struct State
		{
			ConstraintSolverSites sites;
			/// sites::IvpCorePosition, the position the core's matrix at a time is made from
			std::ptrdiff_t corePosition = 0;
			/// sites::HkPulleyFirstPoint and HkPulleySecondPoint
			std::ptrdiff_t pulleyPoints[2] = {};
			std::optional<Detour> detour;
			SolveFn original = nullptr;
		};

		std::optional<State>& Installed()
		{
			static std::optional<State> state;
			return state;
		}

		template <class T>
		T Field(const void* base, std::ptrdiff_t offset)
		{
			return ReadAt<T>(reinterpret_cast<std::uintptr_t>(base) + offset);
		}

		/// Every distinct core's origin and position in the system, and the first far origin. The penetration push makes a
		/// core's matrix from its position, so both move with the shift
		std::optional<Origin> Collect(const State& state, void* system, std::vector<SavedOrigin>& saved)
		{
			const auto& offsets = state.sites;
			std::optional<Origin> far;
			auto count = Field<std::uint16_t>(system, offsets.bodyCountOffset);
			auto bodies = Field<void**>(system, offsets.bodiesOffset);
			for (std::uint16_t i = 0; i < count; ++i)
			{
				void* core = bodies[i] ? Field<void*>(bodies[i], offsets.coreOffset) : nullptr;
				if (!core)
					continue;

				auto origin = reinterpret_cast<Origin*>(reinterpret_cast<std::uintptr_t>(core) + offsets.coreOriginOffset);
				if (std::ranges::any_of(saved, [&](const SavedOrigin& s) { return s.origin == origin; }))
					continue;

				auto position = reinterpret_cast<Origin*>(reinterpret_cast<std::uintptr_t>(core) + state.corePosition);
				saved.push_back({origin, *origin});
				saved.push_back({position, *position});
				if (!far && IsFarIvp(origin->data()))
					far = *origin;
			}
			return far;
		}

		/// Far pulleys' points, as they'd be with the bodies shifted
		void ShiftPulleys(const State& state, void* system, const Origin& shift, std::vector<SavedFloats>& saved)
		{
			const auto& offsets = state.sites;
			auto count = Field<std::uint16_t>(system, offsets.constraintCountOffset);
			auto constraints = Field<void**>(system, offsets.constraintsOffset);
			for (std::uint16_t i = 0; i < count; ++i)
			{
				auto pulley = constraints[i] ? ListedPulley(constraints[i]) : std::nullopt;
				if (!pulley)
					continue;
				for (int k = 0; k < 2; ++k)
				{
					auto at = reinterpret_cast<Floats*>(static_cast<std::byte*>(pulley->pulley) + state.pulleyPoints[k]);
					saved.push_back({at, *at});
					const auto& point = pulley->points[k];
					*at = {static_cast<float>(point.x - shift[0]), static_cast<float>(point.y - shift[1]), static_cast<float>(point.z - shift[2])};
				}
			}
		}

		void SolveHook(void* system, void* info, void* unused)
		{
			const State& state = *Installed();
			thread_local std::vector<SavedOrigin> saved;
			saved.clear();

			auto shift = Collect(state, system, saved);
			if (!shift)
				return state.original(system, info, unused);

			for (const SavedOrigin& s : saved)
				*s.origin = {s.value[0] - (*shift)[0], s.value[1] - (*shift)[1], s.value[2] - (*shift)[2]};
			thread_local std::vector<SavedFloats> pulleys;
			pulleys.clear();
			ShiftPulleys(state, system, *shift, pulleys);

			state.original(system, info, unused);

			for (const SavedOrigin& s : saved)
				*s.origin = s.value;
			for (const SavedFloats& s : pulleys)
				*s.at = s.value;
		}
	}

	std::expected<ConstraintSolverSites, std::string> ConstraintSolverSites::Locate(const ModuleImage& image)
	{
		auto solve = sites::ConstraintSystemSolve.Resolve(image);
		if (!solve)
			return std::unexpected(solve.error());

		auto codeEnd = reinterpret_cast<std::uintptr_t>(image.code.data() + image.code.size());
		std::span<const std::byte> body{reinterpret_cast<const std::byte*>(solve->Address()),
			std::min<std::size_t>(SolveReach, codeEnd - solve->Address())};

		auto bodies = sites::ConstraintSystemBodies.ResolveIn(body);
		if (!bodies)
			return std::unexpected(bodies.error());
		auto cores = sites::CoreOrigins.ResolveIn(body);
		if (!cores)
			return std::unexpected(cores.error());
		auto constraints = sites::ConstraintSystemConstraints.ResolveIn(body);
		if (!constraints)
			return std::unexpected(constraints.error());

		auto bodiesOffset = bodies->Capture<std::ptrdiff_t>("bodies");
		auto bodyCountOffset = bodies->Capture<std::ptrdiff_t>("bodyCount");
		auto coreOffset = cores->Capture<std::ptrdiff_t>("core");
		auto secondCoreOffset = cores->Capture<std::ptrdiff_t>("secondCore");
		auto coreOriginOffset = cores->Capture<std::ptrdiff_t>("origin");
		auto constraintsOffset = constraints->Capture<std::ptrdiff_t>("constraints");
		auto constraintCountOffset = constraints->Capture<std::ptrdiff_t>("constraintCount");
		for (const auto* offset : {&bodiesOffset, &bodyCountOffset, &coreOffset, &secondCoreOffset, &coreOriginOffset, &constraintsOffset,
				 &constraintCountOffset})
		{
			if (!*offset)
				return std::unexpected(offset->error());
		}

		ConstraintSolverSites found{
			.solve = solve->Address(),
			.bodiesOffset = *bodiesOffset,
			.bodyCountOffset = *bodyCountOffset,
			.coreOffset = *coreOffset,
			.coreOriginOffset = *coreOriginOffset,
			.constraintsOffset = *constraintsOffset,
			.constraintCountOffset = *constraintCountOffset,
		};
		if (*secondCoreOffset != found.coreOffset)
			return std::unexpected("constraint system solve reads two different core offsets");
		return found;
	}

	std::expected<void, std::string> ConstraintSolverPatch::Apply(const ModuleImage& image)
	{
		auto found = ConstraintSolverSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto firstPoint = sites::HkPulleyFirstPoint.Get();
		auto secondPoint = sites::HkPulleySecondPoint.Get();
		if (!firstPoint || !secondPoint)
			return std::unexpected(!firstPoint ? firstPoint.error() : secondPoint.error());
		auto corePosition = sites::IvpCorePosition.Get();
		if (!corePosition)
			return std::unexpected(corePosition.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(found->solve), reinterpret_cast<void*>(&SolveHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto& state = Installed();
		state.emplace();
		state->sites = *found;
		state->pulleyPoints[0] = *firstPoint;
		state->pulleyPoints[1] = *secondPoint;
		state->corePosition = *corePosition;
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
