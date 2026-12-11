#pragma once

// What the server is, in GameUI's loading dialog and the dialog saying why the game was disconnected. Drawn by
// gmx_vgui.dll (src/vgui), which is built against the Source SDK for VGUI2's own controls

namespace gmx::client
{
	/// Main thread, once the main menu is up. Loads gmx_vgui.dll the first time
	void InstallVguiStatus();
}
