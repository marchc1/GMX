#include "gmx/world/studio_model.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

// The input is three files end to end: two u32 sizes, then the MDL, the VVD and the VTX
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
	if (size < 8)
		return 0;
	std::uint32_t mdlSize = 0, vvdSize = 0;
	std::memcpy(&mdlSize, data, 4);
	std::memcpy(&vvdSize, data + 4, 4);
	data += 8;
	size -= 8;
	if (mdlSize > size || vvdSize > size - mdlSize)
		return 0;
	std::span<const std::uint8_t> mdl(data, mdlSize), vvd(data + mdlSize, vvdSize), vtx(data + mdlSize + vvdSize, size - mdlSize - vvdSize);
	static_cast<void>(gmx::world::ParseStudioModel(mdl, vvd, vtx, static_cast<int>(mdlSize % 3)));
	return 0;
}
