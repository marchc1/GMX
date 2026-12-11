#include "gmx/world/vtf.h"

#include <cstddef>
#include <cstdint>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
	static_cast<void>(gmx::world::ParseVtf({data, size}));
	return 0;
}
