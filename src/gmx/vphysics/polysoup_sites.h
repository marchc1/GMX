#pragma once

#include "gmx/patching/site.h"

// vphysics.dll's sites for the polysoup materials patch (polysoup_patch.h)

namespace gmx::vphysics::sites
{
	/// ConvertPolysoupToCollide's search for a ledge's material, in its loop over the ledges (sub_180009B30 in
	/// 2026.12.03, the search at 0x180009C1D). The pattern starts 0x1D bytes before it:
	///   mov rax, [r11+rcx]           the ledge
	///   movzx r8d, byte [rax+0x13]   its first triangle's material
	///   lea rdx, [rax+0x10]          its triangles
	///   movsx r9d, word [rax+0xC]    how many
	///   ...
	///   search: movzx eax, byte [rdx+3] / and eax, 0x7F / cmovne r8d, eax / add rdx, 0x10 / sub rcx, 1 / jnz / jmp write
	///   write:  shl r8d, 24 / ... xor [rdx-0x10], ecx / sub r9, 1 / jnz
	inline constexpr Site PolysoupLedgeSearch = Site("ConvertPolysoupToCollide's ledge loop")
		.WithSignature(Windows64,
			"49 8B 04 0B 44 0F B6 40 13 48 8D 50 10 44 0F BF 48 0C 41 83 E0 7F 75 1F 45 85 C9 7E 45 "
			"41 8B C9 0F B6 42 03 83 E0 7F 44 0F 45 C0 48 83 C2 10 48 83 E9 01 75 EB EB 05 "
			"45 85 C9 7E 26 41 C1 E0 18",
			-0x1D)
		// Linux (0x23D74 in the dev build), with the material in esi and the count in edi, 4 bytes in:
		//   test edi, edi / jle next
		//   search: lea ecx, [rdi+1] / xor esi, esi / shl rcx, 4 / add rcx, rax
		//           movzx eax, byte [rdx+3] / and eax, 0x7F / cmovne esi, eax / add rdx, 0x10 / cmp rdx, rcx / jne
		//   and esi, 0x7F / jmp write
		.WithSignature(LinuxDev64,
			"85 FF 7E ?? 8D 4F 01 31 F6 48 C1 E1 04 48 01 C1 0F B6 42 03 83 E0 7F 0F 45 F0 48 83 C2 10 48 39 CA 75 ED 83 E6 7F E9",
			-4);
}
