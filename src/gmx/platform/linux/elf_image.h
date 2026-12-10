#pragma once

#include "gmx/platform/module.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>

// Loaded ELF objects as ModuleImages. Each takes the name its Windows build has, which is what patches ask for:
// engine_srv.so is engine.dll, libtier0_srv.so tier0.dll

namespace gmx::platform::linux_elf
{
	std::string LogicalName(std::string_view fileName);

	/// The loaded object whose file name (or logical name) is name
	std::optional<ModuleImage> FindByName(std::string_view name);
	std::optional<ModuleImage> FindContaining(const void* address);
	void ForEach(const std::function<void(const ModuleImage&)>& visit);
}
