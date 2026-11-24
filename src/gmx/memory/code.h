#pragma once

#include <cstdint>
#include <cstring>
#include <expected>
#include <format>
#include <string>

namespace gmx
{
	template <class T>
	T ReadAt(std::uintptr_t address)
	{
		T value;
		std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
		return value;
	}

	/// Target of a rel32 operand that ends the instruction
	inline std::uintptr_t RelativeTarget(std::uintptr_t displacementAddress)
	{
		return displacementAddress + sizeof(std::int32_t) + ReadAt<std::int32_t>(displacementAddress);
	}

	/// Target of an E8 call
	inline std::expected<std::uintptr_t, std::string> CallTarget(std::uintptr_t instruction)
	{
		if (ReadAt<std::uint8_t>(instruction) != 0xE8)
			return std::unexpected(std::format("no call at {:#x}", instruction));
		return RelativeTarget(instruction + 1);
	}
}
