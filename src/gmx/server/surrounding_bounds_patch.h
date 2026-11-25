#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// CCollisionProperty works an entity's surrounding bounds out in world space as float, then keeps them relative to
// its origin: far out both are quantized, 1024 units at 2^33, and so is everything the partition finds.
// Far out they're worked out with the entity at the origin, which leaves the relative bounds exact, and the
// partition is given them around the double origin

namespace gmx::server
{
	struct SurroundingBoundsSites
	{
		/// CCollisionProperty::WorldSpaceSurroundingBounds
		std::uintptr_t worldSpaceSurroundingBounds = 0;

		static std::expected<SurroundingBoundsSites, std::string> Locate(const ModuleImage& image);
	};

	class SurroundingBoundsPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server surrounding bounds"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
