#include "gmx/world/pakfile.h"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
	static_cast<void>(gmx::world::ReadPakfile({data, size}));
	return 0;
}
