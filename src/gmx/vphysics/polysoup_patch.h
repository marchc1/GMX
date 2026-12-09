#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>
#include <expected>
#include <string>

// ConvertPolysoupToCollide gives each ledge's triangles one material. When the first triangle's is 0 it looks through
// the rest for one, walking its pointer past the ledge, and then writes them all from there: over what comes next in
// the compact surface. Every polysoup triangle is a ledge of its own, so with material 0 (GMX's ground and meshes) some
// triangles near the start lose their collision. This looks without moving the pointer

namespace gmx::vphysics
{
	struct PolysoupSites
	{
		/// The search through a ledge's triangles for a material, inside ConvertPolysoupToCollide
		std::uintptr_t search = 0;

		static std::expected<PolysoupSites, std::string> Locate(const ModuleImage& image);
	};

	class PolysoupPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics polysoup materials"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
