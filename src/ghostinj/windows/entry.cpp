#include "gmx/boot.h"
#include "gmx/platform/cpu_features.h"

#include <cstdio>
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
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		DisableThreadLibraryCalls(instance);
		RequireCpu();
		gmx::Boot();
	}

	return TRUE;
}
