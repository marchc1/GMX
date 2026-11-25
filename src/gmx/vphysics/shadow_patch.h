#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// A shadow controller keeps its target in double, but IPhysicsObject::UpdateShadow hands it a float: 1024-unit
// steps at 2^33, and a held prop jumps between them. Far out, when the float stands for a double (the entity's
// own origin, or one a Lua wrapper has the double of), the target is that double.
// The player controller is the same, and only takes a target when its float moved

namespace gmx::vphysics
{
	struct ShadowSites
	{
		/// CShadowController::Update
		std::uintptr_t update = 0;
		/// CPlayerController::Update
		std::uintptr_t playerUpdate = 0;
		/// IVP_U_Matrix::vimult4, world to the ground's space
		std::uintptr_t toGroundSpace = 0;

		static std::expected<ShadowSites, std::string> Locate(const ModuleImage& image);
	};

	class ShadowPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics shadow targets"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
