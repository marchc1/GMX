#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// server.dll's typedescription_t layout, for reading its datadesc tables (datadesc.h)

namespace gmx::server::sites
{
	// typedescription_t, as the shipped x64 server.dll lays it out: fieldType before fieldName, fieldOffset after it.
	// The same in GCC's server_srv.so, whose tables are all static data
	inline constexpr Value<std::ptrdiff_t> TypeFromName =
		Value<std::ptrdiff_t>("typedescription_t::fieldType, from fieldName").With(Windows64, -8).With(LinuxDev64, -8);
	inline constexpr Value<std::ptrdiff_t> OffsetFromName =
		Value<std::ptrdiff_t>("typedescription_t::fieldOffset, from fieldName").With(Windows64, 8).With(LinuxDev64, 8);
}
