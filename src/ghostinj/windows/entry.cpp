#include "gmx/boot.h"
#include "gmx/platform/cpu_features.h"

#if !defined(SWDS)
#include "gmx/client/shader_api_patch.h"
#include "gmx/client/shader_dll_patch.h"
#include "gmx/patching/patch_registry.h"

#include <memory>
#endif

#include <cstdio>
#include <windows.h>

namespace
{
#if !defined(SWDS)
	void AddClientPatches(gmx::PatchRegistry& registry)
	{
		registry.Add(std::make_unique<gmx::client::ShaderDllPatch>());
		registry.Add(std::make_unique<gmx::client::ShaderApiPatch>());
	}
#endif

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
#if defined(SWDS)
		gmx::Boot();
#else
		gmx::Boot(AddClientPatches);
#endif
	}

	return TRUE;
}
