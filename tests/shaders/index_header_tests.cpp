#include "gmx/shaders/index_header.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <sstream>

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
}

TEST(IndexHeader, StaticIndexesStartAtTheDynamicCount)
{
	auto spec = gmx::shaders::ComboSpec::Parse("lightmappedgeneric_vs30", "lightmappedgeneric_vs20.fxc", StdShaders());
	ASSERT_TRUE(spec.has_value());
	auto header = gmx::shaders::IndexHeader("lightmappedgeneric_vs30", &*spec);
	EXPECT_NE(header.find("class lightmappedgeneric_vs30_Static_Index"), std::string::npos);
	EXPECT_NE(header.find("class lightmappedgeneric_vs30_Dynamic_Index"), std::string::npos);
	EXPECT_NE(header.find("( 8u * (unsigned)( m_nENVMAP_MASK - 0 ) )"), std::string::npos);
	EXPECT_NE(header.find("( 1u * (unsigned)( m_nFASTPATH - 0 ) )"), std::string::npos);
	EXPECT_NE(header.find("#define shaderStaticTest_lightmappedgeneric_vs30 vsh_forgot_to_set_static_ENVMAP_MASK"), std::string::npos);
}

TEST(IndexHeader, DefaultsStartSetAndArentChecked)
{
	auto spec = gmx::shaders::ComboSpec::Parse("cloak_blended_pass_ps30", "cloak_blended_pass_ps2x.fxc", StdShaders());
	ASSERT_TRUE(spec.has_value());
	auto header = gmx::shaders::IndexHeader("cloak_blended_pass_ps30", &*spec);
	EXPECT_NE(header.find("m_nCONVERT_TO_SRGB =  g_pHardwareConfig->NeedsShaderSRGBConversion();"), std::string::npos);
	EXPECT_EQ(header.find("psh_forgot_to_set_static_CONVERT_TO_SRGB"), std::string::npos);
	EXPECT_NE(header.find("psh_forgot_to_set_static_BUMPMAP"), std::string::npos);
}

TEST(IndexHeader, SourcesFollowValvesNames)
{
	auto read = StdShaders();
	EXPECT_EQ(gmx::shaders::FxcSourceFor("lightmappedgeneric_ps20b", read), "lightmappedgeneric_ps2x.fxc");
	EXPECT_EQ(gmx::shaders::FxcSourceFor("skin_ps30", read), "skin_ps20b.fxc");
	EXPECT_EQ(gmx::shaders::FxcSourceFor("lightmappedgeneric_flashlight_vs11", read), "lightmappedgeneric_flashlight_vs11.fxc");
	EXPECT_EQ(gmx::shaders::FxcSourceFor("worldvertextransition", read), "");
}

TEST(IndexHeader, AsmShadersGetTheirVariables)
{
	auto text = StdShaders()("WorldVertexTransition.vsh");
	ASSERT_TRUE(text.has_value());
	auto spec = gmx::shaders::ComboSpec::ParseAsm(*text);
	ASSERT_FALSE(spec.Dynamics().empty());
	EXPECT_EQ(spec.Dynamics()[0].name, "DOWATERFOG");
	auto header = gmx::shaders::IndexHeader("worldvertextransition", &spec);
	EXPECT_NE(header.find("class worldvertextransition_Dynamic_Index"), std::string::npos);
}
