#include "gmx/world/keyvalue_text.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
	std::string_view text(reinterpret_cast<const char*>(data), size);
	auto root = gmx::world::ParseKeyValueTree(text);
	for (const auto& child : root.children)
	{
		static_cast<void>(child.Number("density"));
		if (const auto* group = child.Child("group"))
			static_cast<void>(group->Number("alpha"));
	}
	return 0;
}
