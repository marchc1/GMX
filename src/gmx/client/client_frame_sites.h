#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// client.dll's sites for the client's frame (client_frame_patch.h)

namespace gmx::client::sites
{
	// CInterpolatedVar<Vector>: the value it watches, its ring of { double time, Vector value }, the last networked
	// value
	inline constexpr Value<std::ptrdiff_t> HistoryValue = Value<std::ptrdiff_t>("CInterpolatedVar: m_pValue").With(Windows64, 0x08);
	inline constexpr Value<std::ptrdiff_t> HistoryEntries =
		Value<std::ptrdiff_t>("CInterpolatedVar: m_VarHistory's elements").With(Windows64, 0x10);
	inline constexpr Value<std::ptrdiff_t> HistoryCapacity =
		Value<std::ptrdiff_t>("CInterpolatedVar: m_VarHistory's capacity").With(Windows64, 0x18);
	inline constexpr Value<std::ptrdiff_t> HistoryFirst =
		Value<std::ptrdiff_t>("CInterpolatedVar: m_VarHistory's first element").With(Windows64, 0x1A);
	inline constexpr Value<std::ptrdiff_t> HistoryCount =
		Value<std::ptrdiff_t>("CInterpolatedVar: m_VarHistory's count").With(Windows64, 0x1C);
	inline constexpr Value<std::ptrdiff_t> HistoryLastNetworked =
		Value<std::ptrdiff_t>("CInterpolatedVar: m_LastNetworkedValue").With(Windows64, 0x20);
	inline constexpr Value<std::size_t> HistoryEntrySize =
		Value<std::size_t>("CInterpolatedVar: a history entry's size").With(Windows64, 0x18);
	inline constexpr Value<std::ptrdiff_t> HistoryEntryValue =
		Value<std::ptrdiff_t>("CInterpolatedVar: a history entry's value").With(Windows64, 0x08);

	// C_RopeKeyframe's rope physics (CBaseRopePhysics): its nodes, how many, its springs, the first two pointing
	// into the rope itself. A node is { position, previous position, predicted }
	inline constexpr Value<std::ptrdiff_t> RopeNodeCount =
		Value<std::ptrdiff_t>("CBaseRopePhysics: m_nNodes, from m_pNodes").With(Windows64, 0x8);
	inline constexpr Value<std::ptrdiff_t> RopeSprings =
		Value<std::ptrdiff_t>("CBaseRopePhysics: m_pSprings, from m_pNodes").With(Windows64, 0x10);
	inline constexpr Value<std::size_t> RopeNodeSize = Value<std::size_t>("CSimplePhysics::CNode's size").With(Windows64, 0x24);

	/// C_SpriteTrail::UpdateTrail (0x1802dd530): m_nFirstStep, m_vecSteps, then the newest step's index in the ring and
	/// its offset. A step starts with its position
	inline constexpr Site TrailSteps = Site("C_SpriteTrail::UpdateTrail")
		.WithSignature(Windows64, "8B 83 30 27 00 00 48 8D BB 30 17 00 00 03 C1 48 FF C8 83 E0 7F 48 C1 E0 05");
	// read from its bytes, which the search needs as they are
	inline constexpr std::size_t TrailStepsDisplacement = 9;
	inline constexpr std::size_t TrailMaskByte = 20;
	inline constexpr std::size_t TrailShiftByte = 24;

	// datamap_t: its fields, how many, its base map. typedescription_t: type, name, offsets (in the entity, packed)
	inline constexpr Value<std::ptrdiff_t> DataMapFields = Value<std::ptrdiff_t>("datamap_t: dataDesc").With(Windows64, 0x0);
	inline constexpr Value<std::ptrdiff_t> DataMapFieldCount = Value<std::ptrdiff_t>("datamap_t: dataNumFields").With(Windows64, 0x8);
	inline constexpr Value<std::ptrdiff_t> DataMapBase = Value<std::ptrdiff_t>("datamap_t: baseMap").With(Windows64, 0x18);
	inline constexpr Value<std::size_t> TypeDescriptionSize = Value<std::size_t>("typedescription_t's size").With(Windows64, 0x58);
	inline constexpr Value<std::ptrdiff_t> TypeDescriptionType =
		Value<std::ptrdiff_t>("typedescription_t: fieldType").With(Windows64, 0x0);
	inline constexpr Value<std::ptrdiff_t> TypeDescriptionName =
		Value<std::ptrdiff_t>("typedescription_t: fieldName").With(Windows64, 0x8);
	inline constexpr Value<std::ptrdiff_t> TypeDescriptionPackedOffset =
		Value<std::ptrdiff_t>("typedescription_t: fieldOffset[TD_OFFSET_PACKED]").With(Windows64, 0x14);
}
