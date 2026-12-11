#pragma once

#include "gmx/patching/site.h"

// engine.dll's for closing a dedicated server for an update (self_update.h)

namespace gmx::update::sites
{
	/// IVEngineServer::ServerCommand(const char*): the line, ending in a newline, goes in the command buffer
	/// (engine.dll 0x180175f70 in 2026.12.03)
	inline constexpr Value<int> ServerCommandSlot = Value<int>("IVEngineServer::ServerCommand slot").With(Windows64, 36).With(LinuxDev64, 36);
}
