#include "gmx/platform/background_window.h"

// The game client's windows: there's no client on Linux

namespace gmx::platform
{
	std::expected<void, std::string> KeepWindowsInBackground()
	{
		return std::unexpected("there are no game windows on Linux");
	}
}
