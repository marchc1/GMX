#include "gmx/shaders/shader_compiler.h"

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

#if defined(_WIN32)

namespace
{
	gmx::shaders::SourceReader StdShaders()
	{
		return [](std::string_view fileName) -> std::optional<std::string> {
			std::ifstream in(std::filesystem::path(GMX_SDK_STDSHADERS_DIR) / fileName, std::ios::binary);
			if (!in)
				return std::nullopt;
			std::ostringstream text;
			text << in.rdbuf();
			return text.str();
		};
	}

	std::uint32_t VersionToken(const std::vector<std::uint8_t>& code)
	{
		std::uint32_t token = 0;
		std::memcpy(&token, code.data(), sizeof(token));
		return token;
	}

	// Every dynamic combo of the first static combo that has any, compiled
	void CompileFirstStatic(std::string_view shader, std::string_view file, std::uint32_t versionToken)
	{
		gmx::shaders::ShaderCompiler compiler(StdShaders());
		auto spec = gmx::shaders::ComboSpec::Parse(shader, file, StdShaders());
		ASSERT_TRUE(spec.has_value());

		std::int64_t first = -1;
		for (std::int64_t s = 0; s < spec->StaticCount() && first < 0; s++)
			for (int d = 0; d < spec->DynamicCount(); d++)
				if (!spec->Skipped(s, d))
				{
					first = s;
					break;
				}
		ASSERT_GE(first, 0);

		auto compiled = compiler.CompileStatic(shader, first * spec->DynamicCount());
		ASSERT_TRUE(compiled.has_value()) << compiled.error();
		ASSERT_EQ(static_cast<int>(compiled->dynamics.size()), spec->DynamicCount());
		for (int d = 0; d < spec->DynamicCount(); d++)
		{
			if (spec->Skipped(first, d))
				EXPECT_TRUE(compiled->dynamics[d].empty()) << shader << " dynamic " << d;
			else
			{
				ASSERT_GE(compiled->dynamics[d].size(), 4u) << shader << " dynamic " << d;
				EXPECT_EQ(VersionToken(compiled->dynamics[d]), versionToken) << shader << " dynamic " << d;
			}
		}
	}
}

TEST(ShaderCompiler, CompilesAStaticCombo)
{
	CompileFirstStatic("lightmappedgeneric_vs30", "lightmappedgeneric_vs20.fxc", 0xfffe0300);
	CompileFirstStatic("vertexlit_and_unlit_generic_ps30", "vertexlit_and_unlit_generic_ps2x.fxc", 0xffff0300);
}

TEST(ShaderCompiler, FindsSourcesLikeValvesBuild)
{
	gmx::shaders::ShaderCompiler compiler(StdShaders());
	EXPECT_EQ(compiler.SourceFile("lightmappedgeneric_ps30").value_or(""), "lightmappedgeneric_ps2x.fxc");
	EXPECT_EQ(compiler.SourceFile("lightmappedgeneric_vs30").value_or(""), "lightmappedgeneric_vs20.fxc");
	EXPECT_FALSE(compiler.SourceFile("nothing_ps30").has_value());
}

TEST(ShaderCompiler, RejectsIndexesBetweenStatics)
{
	gmx::shaders::ShaderCompiler compiler(StdShaders());
	EXPECT_FALSE(compiler.CompileStatic("lightmappedgeneric_vs30", 3).has_value());
}

#endif
