#pragma once

#include <string_view>

namespace gmx
{
	/// Logs the message and kills the process. For when continuing would leave the game half patched.
	[[noreturn]] void Fatal(std::string_view message);
}
