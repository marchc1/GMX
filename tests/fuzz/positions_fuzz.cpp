#include "gmx/engine/bit_buffer.h"
#include "gmx/level/level.h"
#include "gmx/level/level_trace.h"
#include "gmx/mirror/mirror.h"
#include "gmx/partition/spatial_grid.h"
#include "gmxmaplib.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <vector>

namespace level = gmx::level;
namespace math = gmx::math;
namespace partition = gmx::partition;

// Positions a server can send: wide origins come off the wire as any 64 bits, and a hostile server can put the eye
// anywhere. Each goes through the level's traces, contents and lighting, and the partition. The level is the GMX map
// GMX_FUZZ_MAP names, read once. Without it only the wire and the partition are fuzzed

namespace
{
	std::shared_ptr<const level::Level> TheLevel;

	/// A selector byte, then 8 bytes: past 0x40 those bits as a double, else one of the values that break things
	class Values
	{
	public:
		Values(const std::uint8_t* data, std::size_t size) : data_(data), size_(size) {}

		double Next()
		{
			static constexpr double Special[] = {0.0, -0.0, 1.0, -1.0, 16384.0, 32768.0, 1.0e6, 2147483648.0, 1.0e9, 9007199254740992.0,
				9.2233720368547758e18, -9.2233720368547758e18, 1.0e19, 3.4e38, 3.5e38, 1.0e100, 1.0e300, -1.0e300,
				std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity(),
				std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::denorm_min(), std::numeric_limits<double>::max(),
				std::numeric_limits<double>::lowest()};
			if (at_ >= size_)
				return 0.0;
			auto selector = data_[at_++];
			if (selector < 0x40)
				return Special[selector % std::size(Special)];
			double value = 0.0;
			auto take = std::min<std::size_t>(8, size_ - at_);
			std::memcpy(&value, data_ + at_, take);
			at_ += take;
			return value;
		}

		math::Vector3d Vector()
		{
			double x = Next(), y = Next(), z = Next();
			return {x, y, z};
		}

	private:
		const std::uint8_t* data_;
		std::size_t size_;
		std::size_t at_ = 0;
	};

	/// bf_read's fields where the engine has them
	struct alignas(8) FakeBuffer
	{
		std::byte bytes[0x18]{};

		FakeBuffer(const std::uint8_t* data, int bits, int current)
		{
			std::memcpy(bytes + gmx::engine::BufferData, &data, sizeof(data));
			std::memcpy(bytes + gmx::engine::BufferBits, &bits, sizeof(bits));
			std::memcpy(bytes + gmx::engine::BufferCurrent, &current, sizeof(current));
		}
	};
}

extern "C" int LLVMFuzzerInitialize(int*, char***)
{
	char* path = nullptr;
	std::size_t length = 0;
	if (_dupenv_s(&path, &length, "GMX_FUZZ_MAP") != 0 || !path)
	{
		std::fprintf(stderr, "GMX_FUZZ_MAP isn't set: no level to fuzz against\n");
		return 0;
	}
	std::ifstream file(path, std::ios::binary);
	std::free(path);
	std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	gmxmap::Map map;
	std::string error;
	if (!gmxmap::Load(bytes.data(), bytes.size(), map, &error))
	{
		std::fprintf(stderr, "GMX_FUZZ_MAP: %s\n", error.c_str());
		std::abort();
	}
	auto loaded = level::Level::Load("fuzz", std::move(map), level::LightRange::Ldr, level::VertexUse::Shape);
	if (!loaded)
	{
		std::fprintf(stderr, "GMX_FUZZ_MAP: %s\n", loaded.error().c_str());
		std::abort();
	}
	TheLevel = *loaded;
	return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
	if (size < 4)
		return 0;

	// the wire: a wide origin read from where the buffer says it's at
	{
		std::vector<std::uint8_t> copy(data + 4, data + size);
		int current = 0;
		std::memcpy(&current, data, 4);
		FakeBuffer buffer(copy.data(), static_cast<int>(copy.size()) * 8, current);
		auto* in = buffer.bytes;
		static_cast<void>(gmx::engine::ReadBits(in, 1));
		for (int axis = 0; axis < 3; ++axis)
			static_cast<void>(gmx::mirror::Narrow(std::bit_cast<double>(gmx::engine::ReadBits(in, 64))));
	}

	Values values(data, size);
	auto start = values.Vector();
	auto delta = values.Vector();
	auto extents = values.Vector();
	static_cast<void>(gmx::mirror::Narrow(start));

	if (TheLevel)
	{
		const auto& made = *TheLevel;
		static_cast<void>(level::Trace(made, start, delta, extents, 0xFFFFFFFFu));
		static_cast<void>(level::Trace(made, start, delta, {}, 0xFFFFFFFFu));
		static_cast<void>(level::PointContents(made, start));
		static_cast<void>(made.AmbientAt(start));
		static_cast<void>(made.GroundHeight(start.x, start.y));
	}

	partition::SpatialGrid grid(1);
	int tag = 0;
	std::vector<partition::Match> found;
	for (int i = 0; i < 3; ++i)
	{
		auto handle = grid.Create(&tag);
		grid.SetLists(handle, i == 0 ? 1u : 2u);
		grid.Place(handle, {values.Vector(), values.Vector()});
		grid.Move(handle, {start, start + extents});
	}
	grid.QueryBox(3, {start, start + delta}, found);
	grid.QueryPoint(3, start, found);
	grid.QuerySweep(3, {start, delta, extents}, found);
	return 0;
}
