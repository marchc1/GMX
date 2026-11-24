#pragma once

#include "gmx/platform/module.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>

namespace gmx::engine
{
	/// CSpatialPartition in the shipped engine.dll: the methods GMX takes over, and what they rely on
	struct PartitionBinary
	{
		std::uintptr_t createHandleInserted = 0;
		std::uintptr_t createHandle = 0;
		std::uintptr_t destroyHandle = 0;
		std::uintptr_t insert = 0;
		std::uintptr_t removeAll = 0;
		std::uintptr_t remove = 0;
		std::uintptr_t removeAndInsert = 0;
		std::uintptr_t elementMoved = 0;
		std::uintptr_t hideElement = 0;
		std::uintptr_t unhideElement = 0;
		std::uintptr_t installQueryCallbackV1 = 0;
		std::uintptr_t removeQueryCallback = 0;
		std::uintptr_t enumerateInBox = 0;
		std::uintptr_t enumerateInSphere = 0;
		std::uintptr_t enumerateAlongRay = 0;
		std::uintptr_t enumerateAtPoint = 0;
		std::uintptr_t installQueryCallback = 0;
		std::uintptr_t init = 0;

		/// PARTITION_ALL_CLIENT_EDICTS. GMod's has a list past the SDK's
		std::uint32_t clientLists = 0;

		/// The engine's IMDLCache*, and its BeginLock/EndLock slots in bytes. Queries hold that lock
		std::uintptr_t mdlCacheGlobal = 0;
		std::ptrdiff_t mdlBeginLockSlot = 0;
		std::ptrdiff_t mdlEndLockSlot = 0;

		/// Ray_t
		std::ptrdiff_t rayExtentsOffset = 0;
		std::ptrdiff_t rayIsSweptOffset = 0;

		static std::expected<PartitionBinary, std::string> Find(const ModuleImage& image);
	};
}
