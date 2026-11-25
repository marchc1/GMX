#pragma once

#include <expected>
#include <string>
#include <string_view>

// For test runs of the game client next to someone working: with -gmx_background, the game's top level windows open
// off screen and never activate, and it can't take the foreground, clip the cursor or move it. Message boxes go to
// gmx.log instead, answered OK

namespace gmx::platform
{
	inline constexpr std::string_view BackgroundOption = "-gmx_background";

	std::expected<void, std::string> KeepWindowsInBackground();
}
