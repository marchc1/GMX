#include "gmx/engine/partition_binary.h"

#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/rtti.h"

#include <format>
#include <span>

// Slots are MSVC's order for ISpatialPartition: one destructor, and overloads grouped in reverse
// (CreateHandle(ent, lists, mins, maxs) before CreateHandle(ent), Remove(handle) before Remove(lists, handle)).
// The symbolled Linux engine_srv.so of the same build has the same methods. Each one is checked against its code

namespace gmx::engine
{
	namespace
	{
		struct Slot
		{
			int index;
			const char* name;
			const char* pattern;
			std::uintptr_t PartitionBinary::* field;
		};

		constexpr const char* QueryCallbackInstall = "48 85 D2 74 29 48 63 81 2C 02 00 00 83 F8 03 7D 1D";
		constexpr const char* HideOrUnhide = "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 0F B7 EA";
		// mov rbx, [g_pMDLCache] ... call [rax + BeginLock] ... test r12d, PARTITION_ALL_CLIENT_EDICTS
		constexpr const char* BoxQuery =
			"4C 89 4C 24 20 4C 89 44 24 18 53 55 56 57 41 54 41 56 48 83 EC 38 48 8B 1D ?? ?? ?? ?? 4C 8B F1 "
			"4C 89 6C 24 70 48 8B CB 4C 89 7C 24 30 44 8B E2 48 8B 03 FF 90 ?? ?? ?? ?? 41 F7 C4";
		constexpr std::size_t BoxMdlCache = 25;
		constexpr std::size_t BoxBeginLock = 53;
		constexpr std::size_t BoxClientLists = 60;
		constexpr const char* BoxEndLock = "48 8B 03 48 8B CB 48 83 C4 38 41 5E 41 5C 5F 5E 5D 5B 48 FF A0";
		constexpr std::size_t BoxLength = 0x200;
		constexpr const char* RayOrPointQuery =
			"44 88 4C 24 20 4C 89 44 24 18 53 55 56 57 41 54 41 56 48 83 EC 38 48 8B 1D";

		constexpr Slot Slots[] = {
			{1, "CreateHandle(ent, lists, mins, maxs)", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 01 49", &PartitionBinary::createHandleInserted},
			{2, "CreateHandle(ent)", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 83 EC 20 4C 8B F2", &PartitionBinary::createHandle},
			{3, "DestroyHandle", "48 89 5C 24 18 56 48 83 EC 20 0F B7 F2 B8 FF FF 00 00", &PartitionBinary::destroyHandle},
			// m_aHandles[handle].m_fList |= lists
			{4, "Insert", "41 0F B7 C0 4C 8D 04 C0 48 8B 41 20 66 42 09 54 C0 20 C3", &PartitionBinary::insert},
			{5, "Remove(handle)", "0F B7 C2 48 8D 14 C0 48 8B 41 20 33 C9 66 89 4C D0 20 C3", &PartitionBinary::removeAll},
			{6, "Remove(lists, handle)", "41 0F B7 C0 66 F7 D2 4C 8D 04 C0 48 8B 41 20 66 42 21 54 C0 20 C3", &PartitionBinary::remove},
			{7, "RemoveAndInsert", "41 0F B7 C1 3B 41 38", &PartitionBinary::removeAndInsert},
			{8, "ElementMoved", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 20 48 8B 41 20 4D 8B F1 0F B7 FA", &PartitionBinary::elementMoved},
			{9, "HideElement", HideOrUnhide, &PartitionBinary::hideElement},
			{10, "UnhideElement", HideOrUnhide, &PartitionBinary::unhideElement},
			{11, "InstallQueryCallback_V1", QueryCallbackInstall, &PartitionBinary::installQueryCallbackV1},
			{12, "RemoveQueryCallback", "4C 8B C9 48 85 D2 74 55 48 63 81 2C 02 00 00", &PartitionBinary::removeQueryCallback},
			{13, "EnumerateElementsInBox", BoxQuery, &PartitionBinary::enumerateInBox},
			{14, "EnumerateElementsInSphere", "48 89 5C 24 20 4C 89 44 24 18 55 56 57 41 54 41 56 48 83 EC 40 48 8B 1D", &PartitionBinary::enumerateInSphere},
			{15, "EnumerateElementsAlongRay", RayOrPointQuery, &PartitionBinary::enumerateAlongRay},
			{16, "EnumerateElementsAtPoint", RayOrPointQuery, &PartitionBinary::enumerateAtPoint},
			{33, "InstallQueryCallback", QueryCallbackInstall, &PartitionBinary::installQueryCallback},
			{34, "Init", "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 48 8B E9 4D 8B F0", &PartitionBinary::init},
		};

		// CVoxelTree::EnumerateElementsAlongRay: `if (!ray.m_IsSwept)` then the box from m_Start -/+ m_Extents
		constexpr int VoxelTreeRaySlot = 5;
		constexpr const char* VoxelTreeRay =
			"48 89 74 24 20 55 57 41 56 48 8D 6C 24 C1 48 81 EC D0 00 00 00 41 80 78 ?? 00 49 8B F8 44 8B F2 48 8B F1 0F 85";
		constexpr std::size_t VoxelTreeRayIsSwept = 24;
		// subss xmm0, [r8 + m_Extents.x] then addss xmm6, [r8 + m_Extents.x]
		constexpr const char* SubtractExtentsX = "F3 41 0F 5C 40 ?? F3 41 0F 58 70";
		constexpr std::size_t SubtractExtentsOffset = 5;
		constexpr std::size_t VoxelTreeRayLength = 0x80;

		std::span<const std::byte> BytesAt(const ModuleImage& image, std::uintptr_t address, std::size_t length = SIZE_MAX)
		{
			auto begin = reinterpret_cast<std::uintptr_t>(image.image.data());
			if (address < begin || address >= begin + image.image.size())
				return {};
			return image.image.subspan(address - begin, std::min(length, begin + image.image.size() - address));
		}

		std::expected<void, std::string> Check(const ModuleImage& image, std::uintptr_t address, const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", what, signature.error()));
			if (!signature->MatchesStartOf(BytesAt(image, address)))
				return std::unexpected(std::format("{} at {:#x} doesn't look as expected", what, address));
			return {};
		}

		/// Where the one match of pattern starts, searching length bytes from address
		std::expected<std::uintptr_t, std::string> FindWithin(const ModuleImage& image, std::uintptr_t address, std::size_t length,
			const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", what, signature.error()));
			auto found = signature->FindUnique(BytesAt(image, address, length));
			if (!found)
				return std::unexpected(std::format("{}: {}", what, found.error()));
			return address + *found;
		}
	}

	std::expected<PartitionBinary, std::string> PartitionBinary::Find(const ModuleImage& image)
	{
		auto partition = platform::FindVTable(image, "CSpatialPartition");
		if (!partition)
			return std::unexpected(partition.error());
		auto voxelTree = platform::FindVTable(image, "CVoxelTree");
		if (!voxelTree)
			return std::unexpected(voxelTree.error());

		PartitionBinary binary;
		for (const auto& slot : Slots)
		{
			auto function = (*partition)[slot.index];
			if (auto checked = Check(image, function, slot.pattern, slot.name); !checked)
				return std::unexpected(checked.error());
			binary.*slot.field = function;
		}

		auto box = binary.enumerateInBox;
		binary.mdlCacheGlobal = RelativeTarget(box + BoxMdlCache);
		binary.mdlBeginLockSlot = ReadAt<std::int32_t>(box + BoxBeginLock);
		binary.clientLists = ReadAt<std::uint32_t>(box + BoxClientLists);

		auto endLock = FindWithin(image, box, BoxLength, BoxEndLock, "IMDLCache::EndLock in EnumerateElementsInBox");
		if (!endLock)
			return std::unexpected(endLock.error());
		binary.mdlEndLockSlot = ReadAt<std::int32_t>(*endLock + Signature::Parse(BoxEndLock)->Size());

		auto ray = (*voxelTree)[VoxelTreeRaySlot];
		if (auto checked = Check(image, ray, VoxelTreeRay, "CVoxelTree::EnumerateElementsAlongRay"); !checked)
			return std::unexpected(checked.error());
		binary.rayIsSweptOffset = ReadAt<std::uint8_t>(ray + VoxelTreeRayIsSwept);

		auto extents = FindWithin(image, ray, VoxelTreeRayLength, SubtractExtentsX, "Ray_t::m_Extents");
		if (!extents)
			return std::unexpected(extents.error());
		binary.rayExtentsOffset = ReadAt<std::uint8_t>(*extents + SubtractExtentsOffset);

		return binary;
	}
}
