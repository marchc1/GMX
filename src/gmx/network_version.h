#pragma once

#include <cstdint>

namespace gmx
{
	/// What a GMX client and server say to each other, YYYYMMDDRR. Only changes with what goes over the wire: a client
	/// and a server join only when theirs are the same
	inline constexpr std::uint32_t NetworkVersion = 2026121001;
}
