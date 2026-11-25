#pragma once

#include "gmx/vphysics/ivp.h"

#include <array>
#include <cstdint>
#include <optional>

// Havana's pulley keeps its two pulley points in world space, as float: 16 m steps at 2^33.
// Far pulleys keep them here in double, keyed by what their constraint system lists, so the solve can be given
// them relative to wherever it shifts the bodies

namespace gmx::vphysics
{
	struct PulleyPoints
	{
		/// hk_Pulley_Constraint, the listed constraint itself or inside a breakable one
		void* pulley = nullptr;
		/// The vphysics constraint that owns it, kept in every Havana constraint's client data
		void* owner = nullptr;
		/// What the listed constraint and the pulley were made as
		void* listedVTable = nullptr;
		void* pulleyVTable = nullptr;
		/// IVP metres
		std::array<IvpPoint, 2> points;
	};

	/// hk_Constraint's client data, and the pulley's two points (three floats each)
	inline constexpr std::ptrdiff_t ConstraintOwnerOffset = 0x28;
	inline constexpr std::ptrdiff_t PulleyPointOffsets[2] = {0x50, 0x60};

	void RegisterPulley(void* listed, const PulleyPoints& points);
	void ForgetPulley(void* listed);

	/// The pulley behind a constraint a system lists, while it's still the one registered
	std::optional<PulleyPoints> ListedPulley(void* listed);
}
