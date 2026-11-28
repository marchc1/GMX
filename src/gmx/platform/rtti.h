#pragma once

#include "gmx/platform/module.h"

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

// Classes by name, through the type records the compiler leaves in the binary

namespace gmx::platform
{
	/// The vtable a class's own objects start with
	std::expected<const std::uintptr_t*, std::string> FindVTable(const ModuleImage& image, std::string_view className);

	/// The vtable of the base class at baseOffset in a class's objects (a second base's, under multiple inheritance)
	std::expected<const std::uintptr_t*, std::string> FindVTable(const ModuleImage& image, std::string_view className,
		std::uint32_t baseOffset);

	/// Class name of a polymorphic object, as the compiler records it. Empty when it has no type record
	std::string_view ClassNameOf(const void* object);

	/// Whether the object's class is className or derives from it, by its type record
	bool DerivesFrom(const void* object, std::string_view className);

	/// The whole object a base class pointer is part of, by its type record. Null when it has none
	const void* CompleteObject(const void* object);
}
