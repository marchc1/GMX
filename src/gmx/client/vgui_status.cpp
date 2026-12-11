#include "gmx/client/vgui_status.h"

#include "gmx/engine/handshake_patch.h"
#include "gmx/log.h"
#include "gmx/network_version.h"
#include "gmx/platform/process.h"
#include "vgui/gmx_vgui.h"

#include <windows.h>

namespace gmx::client
{
	namespace
	{
		int Server()
		{
			auto server = engine::CurrentServer();
			if (server.rejection == engine::Rejection::ServerNewer)
				return gmxVguiNewer;
			if (server.rejection == engine::Rejection::ServerOlder)
				return gmxVguiOlder;
			switch (server.kind)
			{
			case engine::ServerKind::Checking:
				return gmxVguiChecking;
			case engine::ServerKind::Gmx:
				return gmxVguiGmx;
			case engine::ServerKind::Stock:
				return gmxVguiStock;
			default:
				return gmxVguiLocal;
			}
		}

		unsigned ServerNetwork()
		{
			return engine::CurrentServer().network;
		}

		void Say(const char* message)
		{
			Log::Info("vgui: {}", message);
		}

		const GmxVguiHost host{
			.version = GMX_VGUI_VERSION,
			.server = &Server,
			.serverNetwork = &ServerNetwork,
			.network = NetworkVersion,
			.log = &Say,
		};
	}

	void InstallVguiStatus()
	{
		static bool tried = false;
		if (tried)
			return;
		tried = true;
		auto path = platform::ThisModulePath().replace_filename("gmx_vgui.dll");
		auto* module = LoadLibraryW(path.c_str());
		if (!module)
			return Log::Warning("vgui: no {}, the dialogs don't say what the server is", path.string());
		auto install = reinterpret_cast<GmxVguiInstallFn>(GetProcAddress(module, "GmxVguiInstall"));
		if (!install || !install(&host))
			Log::Warning("vgui: {} didn't start", path.string());
	}
}
