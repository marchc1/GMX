// GMX's launcher.dll for the game client. gmod.exe loads launcher.dll and calls LauncherMain, which starts the
// engine. This one hands over to the stock launcher, kept beside it as launcher_stock.dll, after loading GMX
// (gmx.dll). With -nogmx nothing but the stock launcher runs.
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

	/// A whole argument of the command line, quoted or not: Proton quotes every one ("-nogmx"), Steam on Windows none
	bool HasOption(std::wstring_view option)
	{
		std::wstring_view line(GetCommandLineW());
		std::wstring current;
		bool quoted = false;
		for (auto c : line)
		{
			if (c == L'"')
				quoted = !quoted;
			else if (!quoted && std::iswspace(c))
			{
				if (current == option)
					return true;
				current.clear();
			}
			else
				current.push_back(c);
		}
		return current == option;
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
	if (!HasOption(L"-nogmx"))
	{
		// the engine's HTML system falls back to a bare LoadLibrary("html_chromium.dll"), found here
		SetDllDirectoryW(directory.c_str());
		auto gmxPath = directory / L"gmx.dll";
		if (!Load(gmxPath))
			Complain(L"GMX couldn't load:\n" + gmxPath.wstring() + L"\n\nThe game starts without it. Start it with -nogmx to skip GMX.");
	}
	return main(instance, previous, commandLine, show);
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
		DisableThreadLibraryCalls(instance);
	return TRUE;
}
