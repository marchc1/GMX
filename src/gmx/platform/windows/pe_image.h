#pragma once

#include "gmx/platform/module.h"

#include <string>
#include <string_view>
#include <windows.h>

namespace gmx::platform::windows
{
	ModuleImage ImageFromBase(HMODULE module, std::string name);

	std::string LowercaseName(std::wstring_view name);
}
