#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// Havana's constraints read both bodies' world transforms as float every step: 16 m steps at 2^33.
// Far out, each constraint system is solved with its bodies shifted next to the origin, then put back.
// The solve only changes velocities, so putting the positions back is exact. Far pulleys get their pulley points
// relative to the same shift

namespace gmx::vphysics
{
	struct ConstraintSolverSites
	{
		/// hk_Local_Constraint_System::apply_effector_PSI
		std::uintptr_t solve = 0;
		std::ptrdiff_t bodiesOffset = 0;
		std::ptrdiff_t bodyCountOffset = 0;
		std::ptrdiff_t coreOffset = 0;
		std::ptrdiff_t coreOriginOffset = 0;
		std::ptrdiff_t constraintsOffset = 0;
		std::ptrdiff_t constraintCountOffset = 0;

		static std::expected<ConstraintSolverSites, std::string> Locate(const ModuleImage& image);
	};

	class ConstraintSolverPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics far constraints"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
