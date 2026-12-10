#include "gmx/boot.h"
#include "gmx/platform/cpu_features.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>

// dedicated_srv.so dlopens <cwd>/ghostinj64.dll with -usegh, before engine_srv.so: GMX starts from its constructor

namespace
{
	// This file is built without AVX so the check can run on any CPU
	void RequireCpu()
	{
#if defined(GMX_REQUIRES_AVX2)
		if (gmx::platform::CpuHasAvx2())
			return;

		std::fputs("[GMX] FATAL: this build needs a CPU with AVX2 and FMA\n", stderr);
		_exit(1);
#endif
	}

	/// -nogmx. Not platform::HasLaunchOption, which is in the AVX build
	bool NoGmx()
	{
		std::ifstream file("/proc/self/cmdline", std::ios::binary);
		std::string all{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
		for (std::size_t at = 0; at < all.size(); at += std::strlen(all.c_str() + at) + 1)
		{
			if (std::strcmp(all.c_str() + at, "-nogmx") == 0)
				return true;
		}
		return false;
	}

	[[gnu::constructor]] void Start()
	{
		if (NoGmx())
			return;
		RequireCpu();
		gmx::Boot();
	}
}
