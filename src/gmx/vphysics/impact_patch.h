#pragma once

#include "gmx/patching/patch.h"

#include <cstddef>
#include <cstdint>

namespace gmx::vphysics
{
	struct FastImpactSites
	{
		std::uintptr_t solveImpact = 0;
		std::ptrdiff_t psiTimeOffset = 0;

		static std::expected<FastImpactSites, std::string> Locate(const ModuleImage& image);
	};

	/// Stops fast boxy bodies passing through each other and the world. See fast_impact.h.
	/// Normal speeds never trigger it
	class FastImpactPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics fast impacts"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
