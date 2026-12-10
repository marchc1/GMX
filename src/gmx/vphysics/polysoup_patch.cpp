#include "gmx/vphysics/polysoup_patch.h"

#include "gmx/platform/process.h"
#include "gmx/vphysics/polysoup_sites.h"

#include <array>
#include <span>

namespace gmx::vphysics
{
	namespace
	{
#if defined(_WIN32)
		// The same search from the last triangle down, by offset from rdx:
		//   mov ecx, r9d / shl ecx, 4
		//   search: movzx eax, byte [rdx+rcx-0xD] / and eax, 0x7F / cmovne r8d, eax / sub ecx, 0x10 / jnz search
		//   jmp write / nop
		constexpr std::array<std::uint8_t, 26> Search = {0x41, 0x8B, 0xC9, 0xC1, 0xE1, 0x04, 0x0F, 0xB6, 0x44, 0x0A, 0xF3, 0x83, 0xE0,
			0x7F, 0x44, 0x0F, 0x45, 0xC0, 0x83, 0xE9, 0x10, 0x75, 0xEF, 0xEB, 0x06, 0x90};
#else
		// GCC's: material in esi, count in edi (above 0 here). The same search from the last triangle down, by offset
		// from rdx, then on to its own "and esi, 0x7F / jmp write" 31 bytes in:
		//   mov ecx, edi / shl ecx, 4
		//   search: movzx eax, byte [rdx+rcx-0xD] / and eax, 0x7F / cmovne esi, eax / sub ecx, 0x10 / jnz search
		//   jmp +8 / nop x8
		constexpr std::array<std::uint8_t, 31> Search = {0x89, 0xF9, 0xC1, 0xE1, 0x04, 0x0F, 0xB6, 0x44, 0x0A, 0xF3, 0x83, 0xE0, 0x7F,
			0x0F, 0x45, 0xF0, 0x83, 0xE9, 0x10, 0x75, 0xF0, 0xEB, 0x08, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
#endif
	}

	std::expected<PolysoupSites, std::string> PolysoupSites::Locate(const ModuleImage& image)
	{
		auto search = sites::PolysoupLedgeSearch.Resolve(image);
		if (!search)
			return std::unexpected(search.error());
		return PolysoupSites{search->Address()};
	}

	std::expected<void, std::string> PolysoupPatch::Apply(const ModuleImage& image)
	{
		auto found = PolysoupSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		if (!platform::WriteCode(reinterpret_cast<void*>(found->search), std::as_bytes(std::span(Search))))
			return std::unexpected("ConvertPolysoupToCollide's ledge loop can't be written");
		return {};
	}
}
