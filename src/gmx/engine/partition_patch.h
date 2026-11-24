#pragma once

#include "gmx/patching/patch.h"

// Takes the engine's spatial partition over with gmx::partition::SpatialGrid: no world bounds, double inside.
// Traces, touches and entity searches all find their candidates here

namespace gmx::engine
{
	class PartitionPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "engine spatial partition"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
