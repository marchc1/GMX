#include "gmx/platform/code_address.h"

#include "gmx/platform/windows/pe_image.h"

#include <array>
#include <filesystem>
#include <format>
#include <windows.h>

namespace gmx::platform
{
	CodeAddress DescribeCode(std::uintptr_t address)
	{
		HMODULE module = nullptr;
		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCWSTR>(address), &module))
			return {.offset = address};

		std::array<wchar_t, MAX_PATH> path{};
		auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
		auto name = std::filesystem::path(std::wstring_view(path.data(), length)).filename();

		auto base = reinterpret_cast<std::uintptr_t>(module);
		CodeAddress code{.module = windows::LowercaseName(name.native()), .offset = address - base};

		DWORD64 imageBase = 0;
		if (auto function = RtlLookupFunctionEntry(address, &imageBase, nullptr))
			code.function = function->BeginAddress;
		return code;
	}

	std::string FormatCode(const CodeAddress& code)
	{
		if (code.module.empty())
			return std::format("0x{:X}", code.offset);
		if (!code.function)
			return std::format("{}+0x{:X}", code.module, code.offset);
		return std::format("{}+0x{:X} in +0x{:X}", code.module, code.offset, code.function);
	}
}
