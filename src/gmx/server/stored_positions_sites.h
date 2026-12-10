#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// server.dll's layouts that stored positions are walked through (stored_positions.h)

namespace gmx::server::sites
{
	// datamap_t
	inline constexpr Value<std::ptrdiff_t> MapFields = Value<std::ptrdiff_t>("datamap_t::dataDesc").With(Windows64, 0x0).With(LinuxDev64, 0x0);
	inline constexpr Value<std::ptrdiff_t> MapFieldCount = Value<std::ptrdiff_t>("datamap_t::dataNumFields").With(Windows64, 0x8).With(LinuxDev64, 0x8);
	inline constexpr Value<std::ptrdiff_t> MapClassName = Value<std::ptrdiff_t>("datamap_t::dataClassName").With(Windows64, 0x10).With(LinuxDev64, 0x10);
	inline constexpr Value<std::ptrdiff_t> MapBase = Value<std::ptrdiff_t>("datamap_t::baseMap").With(Windows64, 0x18).With(LinuxDev64, 0x18);

	// typedescription_t, 0x58 bytes in the shipped x64 server.dll, 0x60 in GCC's server_srv.so: its inputfunc_t member
	// function pointer is 16 bytes, so td and what follows are 8 later
	inline constexpr Value<std::size_t> FieldSize = Value<std::size_t>("typedescription_t's size").With(Windows64, 0x58).With(LinuxDev64, 0x60);
	inline constexpr Value<std::ptrdiff_t> FieldType = Value<std::ptrdiff_t>("typedescription_t::fieldType").With(Windows64, 0x0).With(LinuxDev64, 0x0);
	inline constexpr Value<std::ptrdiff_t> FieldOffset = Value<std::ptrdiff_t>("typedescription_t::fieldOffset").With(Windows64, 0x10).With(LinuxDev64, 0x10);
	inline constexpr Value<std::ptrdiff_t> FieldCount = Value<std::ptrdiff_t>("typedescription_t::fieldSize").With(Windows64, 0x18).With(LinuxDev64, 0x18);
	inline constexpr Value<std::ptrdiff_t> FieldFlags = Value<std::ptrdiff_t>("typedescription_t::flags").With(Windows64, 0x1A).With(LinuxDev64, 0x1A);
	inline constexpr Value<std::ptrdiff_t> FieldEmbeddedMap = Value<std::ptrdiff_t>("typedescription_t::td").With(Windows64, 0x38).With(LinuxDev64, 0x40);
	inline constexpr Value<std::ptrdiff_t> FieldBytes = Value<std::ptrdiff_t>("typedescription_t::fieldSizeInBytes").With(Windows64, 0x40).With(LinuxDev64, 0x48);

	/// CAI_Path's waypoints aren't in its datadesc: m_Waypoints.m_pFirstWaypoint comes first, then each AI_Waypoint_t's
	/// vecLocation, and pNext after its fields
	inline constexpr Value<std::ptrdiff_t> WaypointNext = Value<std::ptrdiff_t>("AI_Waypoint_t::pNext").With(Windows64, 0x28).With(LinuxDev64, 0x28);

	// CAI_Enemies isn't in the NPC's datadesc either: a CUtlMap<CBaseEntity*, AI_EnemyInfo_t*, unsigned char>, its
	// nodes {left, right, parent, tag, key, value} 0x18 bytes from m_Elements, the root after them
	inline constexpr Value<std::ptrdiff_t> EnemiesNodes = Value<std::ptrdiff_t>("CAI_Enemies: its map's nodes").With(Windows64, 0x8).With(LinuxDev64, 0x8);
	inline constexpr Value<std::ptrdiff_t> EnemiesRoot = Value<std::ptrdiff_t>("CAI_Enemies: its map's root").With(Windows64, 0x18).With(LinuxDev64, 0x18);
	inline constexpr Value<std::size_t> EnemyNodeSize = Value<std::size_t>("CAI_Enemies: its map's node size").With(Windows64, 0x18).With(LinuxDev64, 0x18);
	inline constexpr Value<std::ptrdiff_t> EnemyNodeInfo = Value<std::ptrdiff_t>("CAI_Enemies: a node's value").With(Windows64, 0x10).With(LinuxDev64, 0x10);

	// AI_EnemyInfo_t: vLastKnownLocation, vLastSeenLocation
	inline constexpr Value<std::ptrdiff_t> EnemyLastKnown =
		Value<std::ptrdiff_t>("AI_EnemyInfo_t::vLastKnownLocation").With(Windows64, 0x4).With(LinuxDev64, 0x4);
	inline constexpr Value<std::ptrdiff_t> EnemyLastSeen = Value<std::ptrdiff_t>("AI_EnemyInfo_t::vLastSeenLocation").With(Windows64, 0x10).With(LinuxDev64, 0x10);
}
