#pragma once

#include <cstdint>
#include <string>

namespace gmx::platform
{
	/// Where a code address is, as offsets into its module
	struct CodeAddress
	{
		/// Empty when it isn't in any module, and offset is the raw address
		std::string module;
		std::uintptr_t offset = 0;
		/// Start of the function it's in, 0 if unknown (leaf functions have no unwind data)
		std::uintptr_t function = 0;
	};

	CodeAddress DescribeCode(std::uintptr_t address);

	/// "server.dll+0x2E6E5E in +0x2E6D90"
	std::string FormatCode(const CodeAddress& code);
}
