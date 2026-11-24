#include "gmx/platform/module.h"
#include "gmx/platform/process.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

TEST(Module, FindsLoadedModuleWithCode)
{
	auto kernel32 = gmx::platform::FindLoadedModule("KERNEL32.DLL");
	ASSERT_TRUE(kernel32);

	EXPECT_EQ(kernel32->name, "kernel32.dll");
	EXPECT_NE(kernel32->base, 0u);
	EXPECT_FALSE(kernel32->code.empty());
	EXPECT_GE(reinterpret_cast<std::uintptr_t>(kernel32->code.data()), kernel32->base);
}

TEST(Module, MissingModule)
{
	EXPECT_FALSE(gmx::platform::FindLoadedModule("gmx_definitely_not_loaded.dll"));
}

TEST(Module, EnumeratesLoadedModules)
{
	std::vector<std::string> names;
	gmx::platform::ForEachLoadedModule([&](const gmx::ModuleImage& image) { names.push_back(image.name); });

	EXPECT_NE(std::ranges::find(names, "ntdll.dll"), names.end());
	EXPECT_NE(std::ranges::find(names, "gmx_tests.exe"), names.end());
}

TEST(Module, ThisModuleIsTheTestExe)
{
	EXPECT_EQ(gmx::platform::ThisModulePath().filename(), "gmx_tests.exe");
}
