#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// IVP's closest-feature search between two convex shapes walks edges and vertices in world coordinates.
// Far out, double rounding there flips ties between equally close features (an edge parallel to a face)
// until the search gives up as an endless loop and pushes the pair apart as if they interpenetrated.
// Far out, each search runs with both bodies shifted next to the origin, then put back. What it finds is a
// normal and a distance, the same wherever the pair is

namespace gmx::vphysics
{
	struct MindistSites
	{
		/// The two IVP_Mindist recalcs that walk features (sub_180095AD0, sub_180095CB0 in 2026.09.17)
		std::uintptr_t recalc = 0;
		std::uintptr_t recalcExact = 0;
		/// IVP_Real_Object::get_cache_object
		std::uintptr_t getCacheObject = 0;

		static std::expected<MindistSites, std::string> Locate(const ModuleImage& image);
	};

	class MindistPrecisionPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics far contacts"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
