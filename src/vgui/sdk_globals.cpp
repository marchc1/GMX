// The globals tier2.lib and tier3.lib hold and fill in, which vgui_controls expects. sourcesdk-minimal has no x64
// tier3.lib, and its x64 tier2.lib wants a tier0 function its tier0.lib doesn't have

#include "vgui/sdk_globals.h"

#include "filesystem.h"
#include "materialsystem/imaterialsystem.h"
#include "vgui/IInput.h"
#include "vgui/ILocalize.h"
#include "vgui/IPanel.h"
#include "vgui/IScheme.h"
#include "vgui/ISurface.h"
#include "vgui/ISystem.h"
#include "vgui/IVGui.h"

// last include
#include "tier0/memdbgon.h"

IFileSystem* g_pFullFileSystem = nullptr;
IMaterialSystem* materials = nullptr;
vgui::IVGui* g_pVGui = nullptr;
vgui::IInput* g_pVGuiInput = nullptr;
vgui::IPanel* g_pVGuiPanel = nullptr;
vgui::ISurface* g_pVGuiSurface = nullptr;
vgui::ISchemeManager* g_pVGuiSchemeManager = nullptr;
vgui::ISystem* g_pVGuiSystem = nullptr;
vgui::ILocalize* g_pVGuiLocalize = nullptr;

namespace
{
	template <class T>
	void Find(T*& into, const char* name, CreateInterfaceFn* factories, int count)
	{
		for (int i = 0; i < count && !into; ++i)
			into = static_cast<T*>(factories[i](name, nullptr));
	}
}

void ConnectSdkGlobals(CreateInterfaceFn* factories, int count)
{
	Find(g_pFullFileSystem, FILESYSTEM_INTERFACE_VERSION, factories, count);
	Find(materials, MATERIAL_SYSTEM_INTERFACE_VERSION, factories, count);
	Find(g_pVGui, VGUI_IVGUI_INTERFACE_VERSION, factories, count);
	Find(g_pVGuiInput, VGUI_INPUT_INTERFACE_VERSION, factories, count);
	Find(g_pVGuiPanel, VGUI_PANEL_INTERFACE_VERSION, factories, count);
	Find(g_pVGuiSurface, VGUI_SURFACE_INTERFACE_VERSION, factories, count);
	Find(g_pVGuiSchemeManager, VGUI_SCHEME_INTERFACE_VERSION, factories, count);
	Find(g_pVGuiSystem, VGUI_SYSTEM_INTERFACE_VERSION, factories, count);
	Find(g_pVGuiLocalize, VGUI_LOCALIZE_INTERFACE_VERSION, factories, count);
}
