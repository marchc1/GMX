#include "gmxbsplib.h"

#include <cstddef>
#include <cstdint>
#include <string>

// A GMX BSP as the game reads one before the engine loads it: the file, then the stock copy made of it
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
	gmxbsp::Map map;
	std::string error;
	if (!gmxbsp::LoadMemory(data, size, map, &error))
		return 0;
	for (auto& lump : map.stock)
		lump.compressed = false;
	gmxbsp::Bytes stock;
	gmxbsp::NarrowToStock(map, false, stock, &error);
	return 0;
}
