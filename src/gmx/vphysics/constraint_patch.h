#pragma once

#include "gmx/patching/patch.h"
#include "gmx/vphysics/constraint_frames.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

// Puts double attachment frames into vphysics' constraints as they're made (see constraint_frames.h).
// Fixed and sliding frames come from the objects' double poses alone. The rest need to know where the game meant
// the constraint to be, which the server tells through the source provider while it activates a constraint entity

namespace gmx::vphysics
{
	/// The constraint entity being activated right now, if any
	using ConstraintSourceProvider = std::optional<ConstraintSource> (*)();

	void SetConstraintSourceProvider(ConstraintSourceProvider provider);

	struct ConstraintSites
	{
		// vphysics' internal creators, behind IPhysicsEnvironment::Create*Constraint
		std::uintptr_t fixed = 0;
		std::uintptr_t ballsocket = 0;
		std::uintptr_t hinge = 0;
		std::uintptr_t length = 0;
		std::uintptr_t ragdoll = 0;
		std::uintptr_t sliding = 0;
		std::uintptr_t pulley = 0;
		std::uintptr_t spring = 0;
		/// Sets a hinge anchor from a local position in IVP metres
		std::uintptr_t hingeAnchor = 0;
		/// hk_Pulley_Constraint's init from its blueprint, for both its constructors. GCC inlines it into them: on Linux
		/// these are the two constructors, the one taking an environment and the one taking a constraint system
		std::uintptr_t pulleyInit = 0;
		std::uintptr_t pulleyInitInSystem = 0;

		static std::expected<ConstraintSites, std::string> Locate(const ModuleImage& image);
	};

	class ConstraintPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics constraint frames"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
