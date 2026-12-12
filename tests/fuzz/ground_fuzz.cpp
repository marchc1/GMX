#include "gmx/world/features.h"
#include "gmx/world/ground.h"
#include "gmx/world/heightmap_ground.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace world = gmx::world;

// The files gmxc's ground generators read from a map's pakfile. The first byte picks which
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
	if (size < 1)
		return 0;
	std::span<const std::uint8_t> bytes(data + 1, size - 1);
	switch (data[0] % 4)
	{
	case 0:
		if (auto heightmap = world::ParseHeightmap(bytes))
		{
			static_cast<void>(heightmap->At(0.0, 0.0));
			static_cast<void>(heightmap->At(heightmap->originX + heightmap->spacing * 0.5, heightmap->originY - 1.0e9));
		}
		break;
	case 1:
		if (auto blend = world::ParseBlendMap(bytes))
		{
			static_cast<void>(blend->At(0.0, 0.0));
			static_cast<void>(blend->At(blend->originX + blend->spacing * 0.5, blend->originY + 1.0e9));
		}
		break;
	case 2:
		if (auto features = world::ParseFeatures(bytes))
		{
			// paths.cpp's cells
			world::FeatureGrid grid(std::move(*features), 8192.0, 512.0);
			static_cast<void>(grid.Near(-8192.0, -8192.0, 8192.0, 8192.0));
			static_cast<void>(grid.Any(-1.0e6, -1.0e6, 1.0e6, 1.0e6));
		}
		break;
	default:
		static_cast<void>(world::TextureAxis::Parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size())));
		break;
	}
	return 0;
}
