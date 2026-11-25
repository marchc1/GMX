#pragma once

#include "gmx/lua/lua_api.h"

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <vector>

// Where Lua positions lose precision. Wraps every C function in the registry's metatables and in _G and its
// tables, and counts per function:
//   in:  a Vector holding more than its floats went into a stock function, which only reads the floats
//   out: a stock function returned a far Vector (directly or in a table) that only has its floats
// The counts rank what to convert next, like the m_vecAbsOrigin writer log does for C++

namespace gmx::lua
{
	inline constexpr std::string_view TraceLuaOption = "-gmx_trace_lua";

	/// Past this a float can't hold whole units
	inline constexpr double FarComponent = 0x1p24;

	/// ownCode: functions living here are GMX's and are left alone
	std::expected<std::size_t, std::string> InstallPrecisionTracer(const Api& api, lua_State* L, std::span<const std::byte> ownCode);

	struct PrecisionLoss
	{
		std::string function;
		std::size_t in = 0;
		std::size_t out = 0;
	};

	/// Most losses first
	std::vector<PrecisionLoss> PrecisionLosses(std::size_t limit);
}
