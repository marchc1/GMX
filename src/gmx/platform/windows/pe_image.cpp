#include "gmx/platform/windows/pe_image.h"

#include <algorithm>

namespace gmx::platform::windows
{
	ModuleImage ImageFromBase(HMODULE module, std::string name)
	{
		auto base = reinterpret_cast<std::uintptr_t>(module);
		auto dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
		auto nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);

		std::uintptr_t codeStart = UINTPTR_MAX;
		std::uintptr_t codeEnd = 0;

		auto sections = IMAGE_FIRST_SECTION(nt);
		for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i)
		{
			const auto& section = sections[i];
			if (!(section.Characteristics & IMAGE_SCN_MEM_EXECUTE))
				continue;

			auto start = base + section.VirtualAddress;
			codeStart = std::min(codeStart, start);
			codeEnd = std::max(codeEnd, start + section.Misc.VirtualSize);
		}

		ModuleImage image{.name = std::move(name), .base = base};
		image.image = {reinterpret_cast<const std::byte*>(base), nt->OptionalHeader.SizeOfImage};
		if (codeEnd > codeStart)
			image.code = {reinterpret_cast<const std::byte*>(codeStart), codeEnd - codeStart};

		return image;
	}

	std::string LowercaseName(std::wstring_view name)
	{
		// module names are ascii
		std::string result(name.size(), '\0');
		std::ranges::transform(name, result.begin(), [](wchar_t c) {
			auto narrow = static_cast<char>(c);
			return (narrow >= 'A' && narrow <= 'Z') ? static_cast<char>(narrow - 'A' + 'a') : narrow;
		});
		return result;
	}
}
