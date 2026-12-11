#pragma once

/* Between gmx.dll and gmx_vgui.dll, the game client's part built against the Source SDK (VGUI2's own controls).
   Plain C: the two build with different flags and C runtimes */

#define GMX_VGUI_VERSION 1

#ifdef __cplusplus
extern "C" {
#endif

/* What the server being joined, or last joined, is */
enum GmxVguiServer
{
	/* the game's own level, or no remote server */
	gmxVguiLocal,
	gmxVguiChecking,
	gmxVguiGmx,
	gmxVguiStock,
	/* turned away: its network version is newer than ours */
	gmxVguiNewer,
	/* turned away: older */
	gmxVguiOlder,
};

struct GmxVguiHost
{
	int version;
	int (*server)(void);
	/* the server's network version, when it's GMX */
	unsigned (*serverNetwork)(void);
	unsigned network;
	void (*log)(const char* message);
};

/* Exported as GmxVguiInstall. Main thread, once VGUI is up: the server's GMX status in the loading and disconnect
   dialogs. 0 if it couldn't */
typedef int (*GmxVguiInstallFn)(const struct GmxVguiHost* host);

#ifdef __cplusplus
}
#endif
