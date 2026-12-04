// GMX's launcher.dll for the game client. gmod.exe loads launcher.dll and calls LauncherMain, which starts the
// engine. This one hands over to the stock launcher, kept beside it as launcher_stock.dll, after loading GMX
// (gmx.dll) when the game was started with -gmx, and DXVK with -gmx_dxvk too. Without -gmx nothing but the stock
// launcher runs.
// CreateInterface and cvar go straight to the stock one

#include <cwctype>
#include <filesystem>
#include <string>
#include <string_view>
#include <windows.h>

#pragma comment(linker, "/export:CreateInterface=launcher_stock.CreateInterface")
#pragma comment(linker, "/export:cvar=launcher_stock.cvar,DATA")

namespace
{
	using LauncherMainFn = int (*)(HINSTANCE instance, HINSTANCE previous, LPSTR commandLine, int show);

	std::filesystem::path ThisDirectory()
	{
		HMODULE module = nullptr;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&ThisDirectory), &module);
		wchar_t path[MAX_PATH]{};
		auto length = GetModuleFileNameW(module, path, MAX_PATH);
		return std::filesystem::path(std::wstring_view(path, length)).parent_path();
	}

	/// A whole token of the command line
	bool HasOption(std::wstring_view option)
	{
		std::wstring_view line(GetCommandLineW());
		for (auto at = line.find(option); at != std::wstring_view::npos; at = line.find(option, at + 1))
		{
			auto end = at + option.size();
			bool startsToken = at == 0 || std::iswspace(line[at - 1]);
			bool endsToken = end == line.size() || std::iswspace(line[end]);
			if (startsToken && endsToken)
				return true;
		}
		return false;
	}

	HMODULE Load(const std::filesystem::path& path)
	{
		return LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	}

	void Complain(const std::wstring& message)
	{
		MessageBoxW(nullptr, message.c_str(), L"GMX launcher", MB_OK | MB_ICONERROR);
	}
}

extern "C" int LauncherMain(HINSTANCE instance, HINSTANCE previous, LPSTR commandLine, int show)
{
	auto directory = ThisDirectory();
	auto stockPath = directory / L"launcher_stock.dll";
	HMODULE stock = Load(stockPath);
	auto main = stock ? reinterpret_cast<LauncherMainFn>(GetProcAddress(stock, "LauncherMain")) : nullptr;
	if (!main)
	{
		Complain(L"Couldn't load the stock launcher:\n" + stockPath.wstring() +
			L"\n\nVerify the game's files in Steam to put the stock launcher.dll back.");
		return 1;
	}

	// gmx.dll patches each game module as it loads, so it has to be in before the stock launcher starts the engine
	if (HasOption(L"-gmx"))
	{
		// the engine's HTML system falls back to a bare LoadLibrary("html_chromium.dll"), found here
		SetDllDirectoryW(directory.c_str());
		// the game's D3D9 on Vulkan: GMX hands shaderapidx9's Direct3DCreate9 calls to DXVK, and Chromium keeps the system's
		if (HasOption(L"-gmx_dxvk"))
		{
			auto dxvk = directory / L"dxvk" / L"dxvk_d3d9.dll";
			SetEnvironmentVariableW(L"DXVK_LOG_PATH", dxvk.parent_path().c_str());
			if (!Load(dxvk))
				Complain(L"-gmx_dxvk was given, but DXVK couldn't load:\n" + dxvk.wstring() + L"\n\nThe game starts on D3D9.");
		}
		auto gmxPath = directory / L"gmx.dll";
		if (!Load(gmxPath))
			Complain(L"-gmx was given, but GMX couldn't load:\n" + gmxPath.wstring() + L"\n\nThe game starts without it.");
	}
	return main(instance, previous, commandLine, show);
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
		DisableThreadLibraryCalls(instance);
	return TRUE;
}
