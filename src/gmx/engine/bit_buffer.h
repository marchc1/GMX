#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Raw bits in Source's bf_write and bf_read (tier1), which every module builds the same way

namespace gmx::engine
{
	/// bf_write and bf_read: data, bytes, bits, current bit, overflowed
	inline constexpr std::ptrdiff_t BufferData = 0x0;
	inline constexpr std::ptrdiff_t BufferBits = 0xC;
	inline constexpr std::ptrdiff_t BufferCurrent = 0x10;
	inline constexpr std::ptrdiff_t BufferOverflow = 0x14;

	namespace detail
	{
		template <class T>
		T& Field(std::byte* buffer, std::ptrdiff_t offset)
		{
			return *reinterpret_cast<T*>(buffer + offset);
		}
	}

	/// Fails like the engine does: past the end, the buffer overflows and stays at its end
	inline bool BufferRoom(std::byte* buffer, int bits)
	{
		auto& current = detail::Field<int>(buffer, BufferCurrent);
		if (current < 0 || bits < 0 || static_cast<std::int64_t>(current) + bits > detail::Field<int>(buffer, BufferBits))
		{
			current = detail::Field<int>(buffer, BufferBits);
			detail::Field<bool>(buffer, BufferOverflow) = true;
			return false;
		}
		return true;
	}

	/// Bits go least significant first, as bf_write lays them out in its little endian words
	inline void WriteBits(std::byte* out, std::uint64_t value, int bits)
	{
		if (!BufferRoom(out, bits))
			return;
		auto* data = detail::Field<std::uint8_t*>(out, BufferData);
		auto& current = detail::Field<int>(out, BufferCurrent);
		for (int i = 0; i < bits; ++i, ++current)
		{
			std::uint8_t mask = static_cast<std::uint8_t>(1u << (current & 7));
			if ((value >> i) & 1)
				data[current >> 3] |= mask;
			else
				data[current >> 3] &= static_cast<std::uint8_t>(~mask);
		}
	}

	inline std::uint64_t ReadBits(std::byte* in, int bits)
	{
		if (!BufferRoom(in, bits))
			return 0;
		const auto* data = detail::Field<const std::uint8_t*>(in, BufferData);
		auto& current = detail::Field<int>(in, BufferCurrent);
		std::uint64_t value = 0;
		for (int i = 0; i < bits; ++i, ++current)
			value |= static_cast<std::uint64_t>((data[current >> 3] >> (current & 7)) & 1) << i;
		return value;
	}
}
