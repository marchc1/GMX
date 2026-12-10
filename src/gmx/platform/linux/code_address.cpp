#include "gmx/platform/code_address.h"

#include "gmx/platform/linux/elf_image.h"

#include <dlfcn.h>
#include <filesystem>
#include <format>

namespace gmx::platform
{
	CodeAddress DescribeCode(std::uintptr_t address)
	{
		Dl_info info{};
		if (!dladdr(reinterpret_cast<void*>(address), &info) || !info.dli_fname)
			return {.offset = address};
		auto base = reinterpret_cast<std::uintptr_t>(info.dli_fbase);
		CodeAddress code{.module = linux_elf::LogicalName(std::filesystem::path(info.dli_fname).filename().string()), .offset = address - base};
		// only exported functions have a symbol to start from
		if (info.dli_saddr)
			code.function = reinterpret_cast<std::uintptr_t>(info.dli_saddr) - base;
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
