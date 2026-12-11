#pragma once

#include "vgui/gmx_vgui.h"

extern const GmxVguiHost* host;
void Say(const char* format, ...);

/// A row in GameUI's loading dialog saying what the server is, also when it says why the game was disconnected
bool InstallStatus();
