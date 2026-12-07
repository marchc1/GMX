#pragma once

#include "gmx/engine/map_bounds.h"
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

	/// PARTITION_ALL_CLIENT_EDICTS, 0 before the partition is taken over
	partition::ListMask ClientLists();

	/// Whether a found element counts, given its bounds and the point asked about
	using ElementCounted = bool (*)(void* entity, const partition::Bounds& bounds, const math::Vector3d& point);
	/// From a point, as a query takes it, to the nearest element of these lists that counts, up to reach. Main thread
	double NearestElement(partition::ListMask lists, const float* point, double reach, ElementCounted counted);

	class PartitionPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "engine spatial partition"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
