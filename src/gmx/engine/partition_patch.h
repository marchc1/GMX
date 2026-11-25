#pragma once

#include "gmx/patching/patch.h"

// Takes the engine's spatial partition over with gmx::partition::SpatialGrid: no world bounds, double inside.
// Traces, touches and entity searches all find their candidates here

#include "gmx/partition/spatial_grid.h"

#include <optional>

namespace gmx::engine
{
	/// The double bounds behind the float ones the engine gives for an element, when its owner knows them
	using ElementBoundsProvider = std::optional<partition::Bounds> (*)(void* entity, const float* mins, const float* maxs);

	void SetElementBoundsProvider(ElementBoundsProvider provider);

	/// Each element an entity search (box, sphere, point) finds in a query frame, before the engine gets it
	using FoundInFrame = void (*)(void* entity);
	void SetFoundInFrame(FoundInFrame found);

	/// The world's bounds, as the engine gave them to the partition at map load
	std::optional<partition::Bounds> MapBounds();

	class PartitionPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "engine spatial partition"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
