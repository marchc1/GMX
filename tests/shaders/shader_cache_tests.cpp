#include "gmx/shaders/shader_cache.h"

#include <gtest/gtest.h>

#include <filesystem>

#if defined(_WIN32)

namespace
{
	std::filesystem::path TempDirectory()
	{
		auto path = std::filesystem::temp_directory_path() / "gmx_shader_cache_tests";
		std::filesystem::remove_all(path);
		return path;
	}
}

TEST(ShaderCache, StoresAndLoadsAStatic)
{
	auto directory = TempDirectory();
	gmx::shaders::ShaderCache cache(directory, 1);

	gmx::shaders::CompiledStatic compiled;
	compiled.dynamics = {{1, 2, 3}, {}, {4, 5}};
	cache.Store("gmx_test_ps30", 96, compiled);

	auto loaded = cache.Load("gmx_test_ps30", 96);
	ASSERT_TRUE(loaded.has_value());
	EXPECT_EQ(loaded->dynamics, compiled.dynamics);
	EXPECT_FALSE(cache.Load("gmx_test_ps30", 192).has_value());

	std::filesystem::remove_all(directory);
}

TEST(ShaderCache, OtherVersionsGetRemoved)
{
	auto directory = TempDirectory();
	gmx::shaders::CompiledStatic compiled;
	compiled.dynamics = {{7}};
	gmx::shaders::ShaderCache(directory, 1).Store("gmx_test_vs30", 0, compiled);

	gmx::shaders::ShaderCache newer(directory, 2);
	newer.RemoveOtherVersions();
	EXPECT_FALSE(gmx::shaders::ShaderCache(directory, 1).Load("gmx_test_vs30", 0).has_value());

	std::filesystem::remove_all(directory);
}

#endif
