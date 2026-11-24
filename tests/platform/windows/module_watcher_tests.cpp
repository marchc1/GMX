#include "gmx/platform/module_watcher.h"

#include <gtest/gtest.h>

#include <optional>
#include <windows.h>

TEST(ModuleWatcher, SeesModuleLoad)
{
	std::optional<gmx::ModuleImage> seen;
	gmx::platform::ModuleWatcher watcher([&](const gmx::ModuleImage& image) {
		if (image.name == "gmx_test_module.dll")
			seen = image;
	});

	auto module = LoadLibraryA(GMX_TEST_MODULE_PATH);
	ASSERT_NE(module, nullptr);

	ASSERT_TRUE(seen);
	EXPECT_EQ(seen->base, reinterpret_cast<std::uintptr_t>(module));
	EXPECT_FALSE(seen->code.empty());

	FreeLibrary(module);
}

TEST(ModuleWatcher, StopsWhenDestroyed)
{
	int calls = 0;
	{
		gmx::platform::ModuleWatcher watcher([&](const gmx::ModuleImage&) { ++calls; });
	}

	auto module = LoadLibraryA(GMX_TEST_MODULE_PATH);
	ASSERT_NE(module, nullptr);
	FreeLibrary(module);

	EXPECT_EQ(calls, 0);
}
