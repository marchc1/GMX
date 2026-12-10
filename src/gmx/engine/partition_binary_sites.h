#pragma once

#include "gmx/patching/site.h"

#include <cstddef>
#include <string_view>

// engine.dll's sites for the spatial partition (partition_binary.h, partition_patch.h)
//
// Slots are MSVC's order for ISpatialPartition: one destructor, and overloads grouped in reverse
// (CreateHandle(ent, lists, mins, maxs) before CreateHandle(ent), Remove(handle) before Remove(lists, handle)).
// The symbolled Linux engine_srv.so of the same build has the same methods. Each one is checked against its code.
// GCC's order (LinuxDev64) is the declaration order, after two destructor slots: CreateHandle(ent) before
// CreateHandle(ent, lists, mins, maxs), Remove(lists, handle) before RemoveAndInsert before Remove(handle)

namespace gmx::engine::sites
{
	inline constexpr std::string_view PartitionQueryCallbackInstall = "48 85 D2 74 29 48 63 81 2C 02 00 00 83 F8 03 7D 1D";
	inline constexpr std::string_view PartitionHideOrUnhide =
		"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 0F B7 EA";
	inline constexpr std::string_view PartitionRayOrPointQuery =
		"44 88 4C 24 20 4C 89 44 24 18 53 55 56 57 41 54 41 56 48 83 EC 38 48 8B 1D";

	inline constexpr std::string_view LinuxPartitionQueryCallbackInstall = "48 85 F6 74 27 8B 87 ?? ?? ?? ?? 83 F8 02 7F 1C";
	inline constexpr std::string_view LinuxPartitionHideOrUnhide = "55 48 89 E5 41 56 41 55 4C 8D 77 ?? 41 54 41 89 F4 53 48 89 FB E8";
	inline constexpr std::string_view LinuxPartitionQueryStart =
		"55 48 89 E5 41 57 41 56 41 55 41 54 49 89 FC 53 89 F3 48 83 EC 28 48 8D 05 ?? ?? ?? ?? 48 89 55";
	/// The ray (ray, bIsSwept, enumerator) and point (point, bool, enumerator) queries save the same registers
	inline constexpr std::string_view LinuxPartitionRayOrPointQuery =
		"55 48 89 E5 41 57 41 56 41 55 41 54 49 89 FC 53 89 F3 48 83 EC 28 48 8D 05 ?? ?? ?? ?? 48 89 55 ?? 89 4D ?? 4C 89 45";

	inline constexpr Site PartitionCreateHandleInserted = Site("CSpatialPartition::CreateHandle(ent, lists, mins, maxs)")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 1)
		.WithSlot(LinuxDev64, 3)
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 41 89 D7 41 56 4D 89 C6 41 55")
		.WithSignature(Windows64, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 01 49");
	inline constexpr Site PartitionCreateHandle = Site("CSpatialPartition::CreateHandle(ent)")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 2)
		.WithSlot(LinuxDev64, 2)
		.WithSignature(LinuxDev64, "55 48 89 E5 41 56 41 55 4C 8D 77 ?? 49 89 F5 41 54")
		.WithSignature(Windows64, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 83 EC 20 4C 8B F2");
	inline constexpr Site PartitionDestroyHandle = Site("CSpatialPartition::DestroyHandle")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 3)
		.WithSlot(LinuxDev64, 4)
		.WithSignature(LinuxDev64, "66 83 FE FF 0F 84 ?? ?? ?? ?? 55 48 89 E5")
		.WithSignature(Windows64, "48 89 5C 24 18 56 48 83 EC 20 0F B7 F2 B8 FF FF 00 00");
	/// m_aHandles[handle].m_fList |= lists
	inline constexpr Site PartitionInsert = Site("CSpatialPartition::Insert")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 4)
		.WithSlot(LinuxDev64, 5)
		.WithSignature(LinuxDev64, "48 8B 47 ?? 0F B7 D2 48 8D 14 D2 66 09 74 D0 ?? C3")
		.WithSignature(Windows64, "41 0F B7 C0 4C 8D 04 C0 48 8B 41 20 66 42 09 54 C0 20 C3");
	inline constexpr Site PartitionRemoveAll = Site("CSpatialPartition::Remove(handle)")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 5)
		.WithSlot(LinuxDev64, 8)
		.WithSignature(LinuxDev64, "48 8B 57 ?? 0F B7 F6 31 C9 48 8D 04 F6 48 8D 04 C2")
		.WithSignature(Windows64, "0F B7 C2 48 8D 14 C0 48 8B 41 20 33 C9 66 89 4C D0 20 C3");
	inline constexpr Site PartitionRemove = Site("CSpatialPartition::Remove(lists, handle)")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 6)
		.WithSlot(LinuxDev64, 6)
		.WithSignature(LinuxDev64, "48 8B 47 ?? 0F B7 D2 F7 D6 48 8D 14 D2 66 21 74 D0 ?? C3")
		.WithSignature(Windows64, "41 0F B7 C0 66 F7 D2 4C 8D 04 C0 48 8B 41 20 66 42 21 54 C0 20 C3");
	inline constexpr Site PartitionRemoveAndInsert = Site("CSpatialPartition::RemoveAndInsert")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 7)
		.WithSlot(LinuxDev64, 7)
		.WithSignature(LinuxDev64, "48 89 F8 0F B7 F9 3B 78 ?? 7D ?? 66 39 48 ?? 72")
		.WithSignature(Windows64, "41 0F B7 C1 3B 41 38");
	inline constexpr Site PartitionElementMoved = Site("CSpatialPartition::ElementMoved")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 8)
		.WithSlot(LinuxDev64, 9)
		.WithSignature(LinuxDev64, "55 0F B7 C6 48 89 E5 41 57 49 89 D7 41 56 48 8D 14 C0")
		.WithSignature(Windows64, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 20 48 8B 41 20 4D 8B F1 0F B7 FA");
	inline constexpr Site PartitionHideElement = Site("CSpatialPartition::HideElement")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 9)
		.WithSlot(LinuxDev64, 10)
		.WithSignature(LinuxDev64, LinuxPartitionHideOrUnhide)
		.WithSignature(Windows64, PartitionHideOrUnhide);
	inline constexpr Site PartitionUnhideElement = Site("CSpatialPartition::UnhideElement")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 10)
		.WithSlot(LinuxDev64, 11)
		.WithSignature(LinuxDev64, LinuxPartitionHideOrUnhide)
		.WithSignature(Windows64, PartitionHideOrUnhide);
	inline constexpr Site PartitionInstallQueryCallbackV1 = Site("CSpatialPartition::InstallQueryCallback_V1")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 11)
		.WithSlot(LinuxDev64, 12)
		.WithSignature(LinuxDev64, LinuxPartitionQueryCallbackInstall)
		.WithSignature(Windows64, PartitionQueryCallbackInstall);
	inline constexpr Site PartitionRemoveQueryCallback = Site("CSpatialPartition::RemoveQueryCallback")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 12)
		.WithSlot(LinuxDev64, 13)
		.WithSignature(LinuxDev64, "48 85 F6 74 ?? 8B 87 ?? ?? ?? ?? 8D 48 FF")
		.WithSignature(Windows64, "4C 8B C9 48 85 D2 74 55 48 63 81 2C 02 00 00");
	/// mov rbx, [g_pMDLCache] ... call [rax + BeginLock] ... test r12d, PARTITION_ALL_CLIENT_EDICTS
	inline constexpr Site PartitionEnumerateInBox = Site("CSpatialPartition::EnumerateElementsInBox")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 13)
		.WithSlot(LinuxDev64, 14)
		// GCC: lea rax, g_pMDLCache; mov r13, [rax]; call [rax + BeginLock]; and eax, PARTITION_ALL_CLIENT_EDICTS
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 49 89 FC 53 89 F3 48 83 EC 28 48 8D 05 {mdlCache:rel32} 48 89 55 ?? 48 89 4D ?? "
			"44 89 45 ?? 4C 89 4D ?? 4C 8B 28 49 8B 45 00 4C 89 EF FF 90 {beginLock:i32} 89 D8 89 DE 4C 89 E7 25 {clientLists:u32}")
		.WithSignature(Windows64,
			"4C 89 4C 24 20 4C 89 44 24 18 53 55 56 57 41 54 41 56 48 83 EC 38 48 8B 1D {mdlCache:rel32} 4C 8B F1 "
			"4C 89 6C 24 70 48 8B CB 4C 89 7C 24 30 44 8B E2 48 8B 03 FF 90 {beginLock:i32} 41 F7 C4 {clientLists:u32}");
	/// How far into EnumerateElementsInBox EndLock is looked for: GCC's function is 0xD0 long, and the next one ends the same
	inline constexpr Value<std::size_t> PartitionBoxReach = Value<std::size_t>("EnumerateElementsInBox's length")
		.With(Windows64, 0x200).With(LinuxDev64, 0xD0);
	/// In it, from its start: IMDLCache::EndLock
	inline constexpr Site PartitionBoxEndLock = Site("IMDLCache::EndLock in EnumerateElementsInBox")
		.WithSignature(LinuxDev64, "49 8B 45 00 4C 89 EF FF 90 {endLock:i32} 48 83 C4 28 5B")
		.WithSignature(Windows64, "48 8B 03 48 8B CB 48 83 C4 38 41 5E 41 5C 5F 5E 5D 5B 48 FF A0 {endLock:i32}");
	inline constexpr Site PartitionEnumerateInSphere = Site("CSpatialPartition::EnumerateElementsInSphere")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 14)
		.WithSlot(LinuxDev64, 15)
		.WithSignature(LinuxDev64, LinuxPartitionQueryStart)
		.WithSignature(Windows64, "48 89 5C 24 20 4C 89 44 24 18 55 56 57 41 54 41 56 48 83 EC 40 48 8B 1D");
	inline constexpr Site PartitionEnumerateAlongRay = Site("CSpatialPartition::EnumerateElementsAlongRay")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 15)
		.WithSlot(LinuxDev64, 16)
		.WithSignature(LinuxDev64, LinuxPartitionRayOrPointQuery)
		.WithSignature(Windows64, PartitionRayOrPointQuery);
	inline constexpr Site PartitionEnumerateAtPoint = Site("CSpatialPartition::EnumerateElementsAtPoint")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 16)
		.WithSlot(LinuxDev64, 17)
		.WithSignature(LinuxDev64, LinuxPartitionRayOrPointQuery)
		.WithSignature(Windows64, PartitionRayOrPointQuery);
	inline constexpr Site PartitionInstallQueryCallback = Site("CSpatialPartition::InstallQueryCallback")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 33)
		.WithSlot(LinuxDev64, 34)
		.WithSignature(LinuxDev64, LinuxPartitionQueryCallbackInstall)
		.WithSignature(Windows64, PartitionQueryCallbackInstall);
	inline constexpr Site PartitionInit = Site("CSpatialPartition::Init")
		.InVTable("CSpatialPartition")
		.WithSlot(Windows64, 34)
		.WithSlot(LinuxDev64, 35)
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 4C 8D 7F ?? 41 56 49 89 D6 41 55")
		.WithSignature(Windows64, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 48 8B E9 4D 8B F0");

	/// CVoxelTree::EnumerateElementsAlongRay: `if (!ray.m_IsSwept)` then the box from m_Start -/+ m_Extents
	inline constexpr Site VoxelTreeAlongRay = Site("CVoxelTree::EnumerateElementsAlongRay")
		.InVTable("CVoxelTree")
		.WithSlot(Windows64, 5)
		.WithSlot(LinuxDev64, 6)
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 89 CF 41 56 41 55 49 89 FD 41 54 49 89 D4 53 89 F3 48 81 EC ?? ?? ?? ?? 48 8B 05 ?? ?? ?? ?? "
			"4C 89 85 ?? ?? ?? ?? 44 8B B0 ?? ?? ?? ?? 45 85 F6 0F 85 ?? ?? ?? ?? 80 7A {isSwept:u8} 00 0F 84")
		.WithSignature(Windows64,
			"48 89 74 24 20 55 57 41 56 48 8D 6C 24 C1 48 81 EC D0 00 00 00 41 80 78 {isSwept:u8} 00 49 8B F8 44 8B F2 48 8B F1 0F 85");
	/// In it: subss xmm0, [r8 + m_Extents.x] then addss xmm6, [r8 + m_Extents.x]. GCC's unswept box is further on:
	/// movq xmm3, [r12 + m_Extents] then the z from 8 past it, start -/+ extents
	inline constexpr Site VoxelTreeRayExtents = Site("Ray_t::m_Extents")
		.WithSignature(LinuxDev64, "F3 41 0F 7E 5C 24 {extents:u8} 0F 28 C8 F3 41 0F 10 54 24 ?? 0F 5C CB")
		.WithSignature(Windows64, "F3 41 0F 5C 40 {extents:u8} F3 41 0F 58 70");
	/// How far into CVoxelTree::EnumerateElementsAlongRay VoxelTreeRayExtents is looked for
	inline constexpr Value<std::size_t> VoxelTreeRayExtentsReach = Value<std::size_t>("CVoxelTree::EnumerateElementsAlongRay: m_Extents reach")
		.With(Windows64, 0x80)
		.With(LinuxDev64, 0x480);

	// IPartitionQueryCallback: OnPreQuery_V1, OnPreQuery, OnPostQuery, as byte offsets into its vtable
	inline constexpr Value<std::ptrdiff_t> OnPreQueryV1Slot = Value<std::ptrdiff_t>("IPartitionQueryCallback::OnPreQuery_V1 slot offset")
		.With(Windows64, 0x0)
		.With(LinuxDev64, 0x0);
	inline constexpr Value<std::ptrdiff_t> OnPreQuerySlot = Value<std::ptrdiff_t>("IPartitionQueryCallback::OnPreQuery slot offset")
		.With(Windows64, 0x8)
		.With(LinuxDev64, 0x8);
	inline constexpr Value<std::ptrdiff_t> OnPostQuerySlot = Value<std::ptrdiff_t>("IPartitionQueryCallback::OnPostQuery slot offset")
		.With(Windows64, 0x10)
		.With(LinuxDev64, 0x10);
}
