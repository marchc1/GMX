#include "gmx/boot.h"
#include "gmx/platform/cpu_features.h"

#include <cstdio>
#include <cwctype>
#include <string>
#include <string_view>
#include <windows.h>

namespace
{
	// This file is built without AVX so the check can run on any CPU
	void RequireCpu()
	{
#if defined(GMX_REQUIRES_AVX2)
		if (gmx::platform::CpuHasAvx2())
			return;

		const char* message = "[GMX] FATAL: this build needs a CPU with AVX2 and FMA\n";
		OutputDebugStringA(message);
		std::fputs(message, stderr);
		TerminateProcess(GetCurrentProcess(), 1);
#endif
	}

	/// -nogmx, quoted or not. Not platform::HasLaunchOption, which is in the AVX build
	bool NoGmx()
	{
		constexpr std::wstring_view option = L"-nogmx";
		std::wstring current;
		bool quoted = false;
		for (auto c : std::wstring_view(GetCommandLineW()))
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
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		DisableThreadLibraryCalls(instance);
		if (NoGmx())
			return TRUE;
		RequireCpu();
		gmx::Boot();
	}

	return TRUE;
}
