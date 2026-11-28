#pragma once

#include "gmx/lua/lua_api.h"

#include <cstdint>
#include <expected>
#include <span>
#include <string>

// Value math stock does in float on world points: util.DistanceToLine, the ray and box tests, LerpVector, the global
// LocalToWorld. Far out its floats are coarse, so each runs with its points relative to the first of them, taken off
// in double. The points it gives back get it put back on. Near the origin, with float points, it's left to stock

namespace gmx::lua
{
	struct AnchoredFunction
	{
		/// A library's function, or a global without one
		const char* library = nullptr;
		const char* name = nullptr;
		/// Bit n: argument n is a world point
		std::uint32_t points = 0;
		/// Bit n: result n is a world point
		std::uint32_t results = 0;
	};

	/// Both realms' and the client's own
	std::span<const AnchoredFunction> SharedAnchoredFunctions();
	std::span<const AnchoredFunction> ClientAnchoredFunctions();

	/// Wraps every one that exists. Ones that don't are listed in the error, and the rest are still wrapped
	std::expected<void, std::string> InstallAnchoredFunctions(const Api& api, lua_State* L, std::span<const AnchoredFunction> functions);
}
