#include "gmx/lua/userdata_patch.h"
#include "gmx/platform/windows/pe_image.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <windows.h>

// Maps the game's own lua_shared.dll without running it, then finds what the userdata patch needs

TEST(ShippedLuaShared, FindsNewUserdata)
{
	auto path = std::filesystem::path(GMX_GAME_BIN_DIR) / "../../garrysmod/bin/win64/lua_shared.dll";
	if (!std::filesystem::exists(path))
		GTEST_SKIP() << path << " not found";

	auto module = LoadLibraryExW(path.c_str(), nullptr, DONT_RESOLVE_DLL_REFERENCES);
	ASSERT_NE(module, nullptr);
	auto image = gmx::platform::windows::ImageFromBase(module, "lua_shared.dll");

	auto sites = gmx::lua::UserdataSites::Locate(image);
	EXPECT_TRUE(sites) << (sites ? "" : sites.error());
	if (sites)
	{
		// what GMod 2026.09.17 (10175) has as Steam updated it on 2026-12-03
		EXPECT_EQ(sites->newUserdata - image.base, 0xE8D0u);
		EXPECT_EQ(sites->stateOffset, 8);
	}
	FreeLibrary(module);
}
