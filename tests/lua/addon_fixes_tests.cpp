#include "gmx/lua/addon_fixes.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace lua = gmx::lua;

namespace
{
	constexpr std::array Edits{
		lua::SourceEdit{"clamp(x, -16384, 16384)", "clamp(x, MIN_COORD_FLOAT, MAX_COORD_FLOAT)"},
		lua::SourceEdit{"net.WriteFloat( pos.x )", "net.WriteDouble( pos.x )"},
	};
	constexpr lua::AddonFix Fix{"Test", "lua/test/file.lua", Edits};

	TEST(AddonFixes, MatchesTheFileFromAnyRoot)
	{
		EXPECT_TRUE(lua::FixesChunk(Fix, "lua/test/file.lua"));
		EXPECT_TRUE(lua::FixesChunk(Fix, "@lua/test/file.lua"));
		EXPECT_TRUE(lua::FixesChunk(Fix, "addons/test/lua/test/file.lua"));
		EXPECT_FALSE(lua::FixesChunk(Fix, "addons/test/xlua/test/file.lua"));
		EXPECT_FALSE(lua::FixesChunk(Fix, "lua/test/file.lua.bak"));
		EXPECT_FALSE(lua::FixesChunk(Fix, "lua/test/other.lua"));
	}

	TEST(AddonFixes, MakesEveryEdit)
	{
		auto fixed = lua::ApplyFix(Fix, "a = clamp(x, -16384, 16384)\r\nnet.WriteFloat( pos.x )\r\n");
		ASSERT_TRUE(fixed);
		EXPECT_EQ(*fixed, "a = clamp(x, MIN_COORD_FLOAT, MAX_COORD_FLOAT)\r\nnet.WriteDouble( pos.x )\r\n");
	}

	TEST(AddonFixes, LeavesAnUnknownVersionAlone)
	{
		EXPECT_FALSE(lua::ApplyFix(Fix, "a = clamp(x, -16384, 16384)\n"));
		EXPECT_FALSE(lua::ApplyFix(Fix, "clamp(x, -16384, 16384) clamp(x, -16384, 16384) net.WriteFloat( pos.x )"));
	}

	TEST(AddonFixes, FileNamesAreFromTheLuaFolder)
	{
		for (const auto& fix : lua::AddonFixes())
		{
			EXPECT_TRUE(fix.file.starts_with("lua/")) << fix.file;
			EXPECT_FALSE(fix.edits.empty()) << fix.file;
		}
	}

	// GMX_ADDONS_DIR: a garrysmod/addons folder with the addons installed, to check the fixes still match them
	TEST(AddonFixes, MatchTheInstalledAddons)
	{
		std::string root;
#ifdef _WIN32
		char* value = nullptr;
		std::size_t length = 0;
		if (_dupenv_s(&value, &length, "GMX_ADDONS_DIR") == 0 && value)
			root = value;
		std::free(value);
#else
		if (const char* value = std::getenv("GMX_ADDONS_DIR"))
			root = value;
#endif
		if (root.empty())
			GTEST_SKIP() << "GMX_ADDONS_DIR isn't set";
		for (const auto& fix : lua::AddonFixes())
		{
			bool found = false;
			for (const auto& addon : std::filesystem::directory_iterator(root))
			{
				auto path = addon.path() / fix.file;
				if (!std::filesystem::exists(path))
					continue;
				found = true;
				std::ifstream file(path, std::ios::binary);
				std::stringstream source;
				source << file.rdbuf();
				EXPECT_TRUE(lua::ApplyFix(fix, source.str())) << path;
			}
			if (!found)
				std::printf("%s isn't installed\n", std::string(fix.file).c_str());
		}
	}
}
