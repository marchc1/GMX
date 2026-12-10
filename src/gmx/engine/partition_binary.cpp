#include "gmx/engine/partition_binary.h"

#include "gmx/engine/partition_binary_sites.h"

#include <format>
#include <span>

namespace gmx::engine
{
	namespace
	{
		struct Method
		{
			const Site* site;
			std::uintptr_t PartitionBinary::* field;
		};

		constexpr Method Methods[] = {
			{&sites::PartitionCreateHandleInserted, &PartitionBinary::createHandleInserted},
			{&sites::PartitionCreateHandle, &PartitionBinary::createHandle},
			{&sites::PartitionDestroyHandle, &PartitionBinary::destroyHandle},
			{&sites::PartitionInsert, &PartitionBinary::insert},
			{&sites::PartitionRemoveAll, &PartitionBinary::removeAll},
			{&sites::PartitionRemove, &PartitionBinary::remove},
			{&sites::PartitionRemoveAndInsert, &PartitionBinary::removeAndInsert},
			{&sites::PartitionElementMoved, &PartitionBinary::elementMoved},
			{&sites::PartitionHideElement, &PartitionBinary::hideElement},
			{&sites::PartitionUnhideElement, &PartitionBinary::unhideElement},
			{&sites::PartitionInstallQueryCallbackV1, &PartitionBinary::installQueryCallbackV1},
			{&sites::PartitionRemoveQueryCallback, &PartitionBinary::removeQueryCallback},
			{&sites::PartitionEnumerateInBox, &PartitionBinary::enumerateInBox},
			{&sites::PartitionEnumerateInSphere, &PartitionBinary::enumerateInSphere},
			{&sites::PartitionEnumerateAlongRay, &PartitionBinary::enumerateAlongRay},
			{&sites::PartitionEnumerateAtPoint, &PartitionBinary::enumerateAtPoint},
			{&sites::PartitionInstallQueryCallback, &PartitionBinary::installQueryCallback},
			{&sites::PartitionInit, &PartitionBinary::init},
		};


		std::span<const std::byte> BytesAt(const ModuleImage& image, std::uintptr_t address, std::size_t length = SIZE_MAX)
		{
			auto begin = reinterpret_cast<std::uintptr_t>(image.image.data());
			if (address < begin || address >= begin + image.image.size())
				return {};
			return image.image.subspan(address - begin, std::min(length, begin + image.image.size() - address));
		}
	}

	std::expected<PartitionBinary, std::string> PartitionBinary::Find(const ModuleImage& image)
	{
		PartitionBinary binary;
		for (const auto& method : Methods)
		{
			auto found = method.site->Resolve(image);
			if (!found)
				return std::unexpected(found.error());
			binary.*method.field = found->Address();
		}

		auto box = sites::PartitionEnumerateInBox.ResolveAt(binary.enumerateInBox);
		if (!box)
			return std::unexpected(box.error());
		auto mdlCache = box->Capture<std::uintptr_t>("mdlCache");
		auto beginLock = box->Capture<std::ptrdiff_t>("beginLock");
		auto clientLists = box->Capture<std::uint32_t>("clientLists");
		if (!mdlCache || !beginLock || !clientLists)
			return std::unexpected(!mdlCache ? mdlCache.error() : !beginLock ? beginLock.error() : clientLists.error());
		binary.mdlCacheGlobal = *mdlCache;
		binary.mdlBeginLockSlot = *beginLock;
		binary.clientLists = *clientLists;

		auto boxReach = sites::PartitionBoxReach.Get();
		if (!boxReach)
			return std::unexpected(boxReach.error());
		auto endLock = sites::PartitionBoxEndLock.ResolveIn(BytesAt(image, binary.enumerateInBox, *boxReach));
		if (!endLock)
			return std::unexpected(endLock.error());
		auto endLockSlot = endLock->Capture<std::ptrdiff_t>("endLock");
		if (!endLockSlot)
			return std::unexpected(endLockSlot.error());
		binary.mdlEndLockSlot = *endLockSlot;

		auto ray = sites::VoxelTreeAlongRay.Resolve(image);
		if (!ray)
			return std::unexpected(ray.error());
		auto isSwept = ray->Capture<std::ptrdiff_t>("isSwept");
		if (!isSwept)
			return std::unexpected(isSwept.error());
		binary.rayIsSweptOffset = *isSwept;

		auto reach = sites::VoxelTreeRayExtentsReach.Get();
		if (!reach)
			return std::unexpected(reach.error());
		auto extents = sites::VoxelTreeRayExtents.ResolveIn(BytesAt(image, ray->Address(), *reach));
		if (!extents)
			return std::unexpected(extents.error());
		auto extentsOffset = extents->Capture<std::ptrdiff_t>("extents");
		if (!extentsOffset)
			return std::unexpected(extentsOffset.error());
		binary.rayExtentsOffset = *extentsOffset;

		return binary;
	}
}
