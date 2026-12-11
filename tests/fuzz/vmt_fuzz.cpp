#include "gmx/world/keyvalue_text.h"
#include "gmx/world/vmt.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
	std::string_view text(reinterpret_cast<const char*>(data), size);
	static_cast<void>(gmx::world::ParseVmt(text));
	for (const auto& block : gmx::world::ParseKeyValueBlocks(text))
	{
		static_cast<void>(block.Get("origin"));
		static_cast<void>(block.Number("angles"));
	}
	return 0;
}
