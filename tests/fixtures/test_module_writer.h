#pragma once

#include <cstdint>
#include <windows.h>

// The test module's float writer, which stands in for game code

namespace gmx::tests
{
	using WriteVectorFn = void (*)(float* vector, float x, float y, float z);

	inline WriteVectorFn FindWriter(HMODULE module)
	{
		return reinterpret_cast<WriteVectorFn>(GetProcAddress(module, "GmxTestModuleWriteVector"));
	}

	/// Where the writer's code is. Incremental linking exports a jmp to it
	inline bool InWriter(WriteVectorFn writer, std::uintptr_t address)
	{
		auto body = reinterpret_cast<std::uintptr_t>(writer);
		if (*reinterpret_cast<const std::uint8_t*>(body) == 0xE9)
			body += 5 + *reinterpret_cast<const std::int32_t*>(body + 1);
		return address > body && address < body + 64;
	}
}
