// gmx_vgui.dll: the game client's part built against the Source SDK, for VGUI2's own controls. gmx.dll loads it once
// the main menu is up (gmx/client/vgui_status.h)

#include "vgui/gmx_vgui.h"
#include "vgui/sdk_globals.h"
#include "vgui/status.h"

#include "tier1/interface.h"
#include "tier1/strtools.h"
#include "tier1/tier1.h"
#include "vgui_controls/Controls.h"

#include <stdarg.h>
#include <windows.h>

// last include
#include "tier0/memdbgon.h"

const GmxVguiHost* host = nullptr;

void Say(const char* format, ...)
{
	char line[512];
	va_list args;
	va_start(args, format);
	V_vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	host->log(line);
}

namespace
{
	int Report(EXCEPTION_POINTERS* exception)
	{
		const auto* record = exception->ExceptionRecord;
		HMODULE module = nullptr;
		char name[MAX_PATH] = {};
		GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			static_cast<LPCSTR>(record->ExceptionAddress), &module);
		GetModuleFileNameA(module, name, MAX_PATH);
		Say("the loading dialog's row failed: exception %08x at %s+%llx", record->ExceptionCode, V_UnqualifiedFileName(name),
			static_cast<unsigned long long>(static_cast<char*>(record->ExceptionAddress) - reinterpret_cast<char*>(module)));
		return EXCEPTION_EXECUTE_HANDLER;
	}

	// A game update that changes VGUI's interfaces costs the row, not the game
	int InstallGuarded()
	{
		__try
		{
			return InstallStatus() ? 1 : 0;
		}
		__except (Report(GetExceptionInformation()))
		{
			return 0;
		}
	}
}

extern "C" __declspec(dllexport) int GmxVguiInstall(const GmxVguiHost* from)
{
	if (!from || from->version != GMX_VGUI_VERSION)
		return 0;
	host = from;

	// the surface has to come from vguimatsurface, vgui2 hands out one of its own
	static CreateInterfaceFn factories[8];
	int count = 0;
	for (const char* module : {"vguimatsurface.dll", "vgui2.dll", "engine.dll", "materialsystem.dll", "filesystem_stdio.dll", "vstdlib.dll"})
	{
		if (!GetModuleHandleA(module))
			continue;
		if (CreateInterfaceFn factory = Sys_GetFactory(module))
			factories[count++] = factory;
	}
	ConnectTier1Libraries(factories, count);
	ConnectSdkGlobals(factories, count);
	if (!vgui::VGui_InitInterfacesList("gmx_vgui", factories, count))
	{
		Say("VGUI's interfaces aren't there");
		return 0;
	}
	return InstallGuarded();
}
