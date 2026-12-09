#include "gmx/vphysics/polysoup_patch.h"

#include "gmx/memory/signature.h"
#include "gmx/platform/process.h"

#include <array>
#include <format>

namespace gmx::vphysics
{
	namespace
	{
		// ConvertPolysoupToCollide's loop over the ledges (sub_180009B30 in 2026.12.03, the search at 0x180009C1D):
		//   mov rax, [r11+rcx]           the ledge
		//   movzx r8d, byte [rax+0x13]   its first triangle's material
		//   lea rdx, [rax+0x10]          its triangles
		//   movsx r9d, word [rax+0xC]    how many
		//   ...
		//   search: movzx eax, byte [rdx+3] / and eax, 0x7F / cmovne r8d, eax / add rdx, 0x10 / sub rcx, 1 / jnz / jmp write
		//   write:  shl r8d, 24 / ... xor [rdx-0x10], ecx / sub r9, 1 / jnz
		constexpr const char* LedgeLoopPattern =
			"49 8B 04 0B 44 0F B6 40 13 48 8D 50 10 44 0F BF 48 0C 41 83 E0 7F 75 1F 45 85 C9 7E 45 "
			"41 8B C9 0F B6 42 03 83 E0 7F 44 0F 45 C0 48 83 C2 10 48 83 E9 01 75 EB EB 05 "
			"45 85 C9 7E 26 41 C1 E0 18";
		constexpr std::size_t SearchOffset = 0x1D;

		// The same search from the last triangle down, by offset from rdx:
		//   mov ecx, r9d / shl ecx, 4
		//   search: movzx eax, byte [rdx+rcx-0xD] / and eax, 0x7F / cmovne r8d, eax / sub ecx, 0x10 / jnz search
		//   jmp write / nop
		constexpr std::array<std::uint8_t, 26> Search = {0x41, 0x8B, 0xC9, 0xC1, 0xE1, 0x04, 0x0F, 0xB6, 0x44, 0x0A, 0xF3, 0x83, 0xE0,
			0x7F, 0x44, 0x0F, 0x45, 0xC0, 0x83, 0xE9, 0x10, 0x75, 0xEF, 0xEB, 0x06, 0x90};
	}

	std::expected<PolysoupSites, std::string> PolysoupSites::Locate(const ModuleImage& image)
	{
		auto signature = Signature::Parse(LedgeLoopPattern);
		if (!signature)
			return std::unexpected(signature.error());
		auto offset = signature->FindUnique(image.code);
		if (!offset)
			return std::unexpected(std::format("ConvertPolysoupToCollide's ledge loop: {}", offset.error()));
		return PolysoupSites{reinterpret_cast<std::uintptr_t>(image.code.data()) + *offset + SearchOffset};
	}

	std::expected<void, std::string> PolysoupPatch::Apply(const ModuleImage& image)
	{
		auto sites = PolysoupSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		if (!platform::WriteCode(reinterpret_cast<void*>(sites->search), std::as_bytes(std::span(Search))))
			return std::unexpected("ConvertPolysoupToCollide's ledge loop can't be written");
		return {};
	}
}
