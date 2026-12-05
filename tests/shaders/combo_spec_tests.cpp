// Combo counts against the .vcs files GMod ships (shaders/fxc in garrysmod_dir.vpk, 2026.09.17): totals and dynamic
// counts from their headers, valid statics and combos from their tables

#include "gmx/shaders/combo_spec.h"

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

	gmx::shaders::ComboSpec Spec(std::string_view shader, std::string_view file)
	{
		auto spec = gmx::shaders::ComboSpec::Parse(shader, file, StdShaders());
		EXPECT_TRUE(spec.has_value()) << (spec ? "" : spec.error());
		return std::move(*spec);
	}

	struct Counted
	{
		std::int64_t statics = 0;
		std::int64_t combos = 0;
	};

	Counted CountValid(const gmx::shaders::ComboSpec& spec)
	{
		Counted counted;
		for (std::int64_t s = 0; s < spec.StaticCount(); s++)
		{
			int valid = 0;
			for (int d = 0; d < spec.DynamicCount(); d++)
				valid += !spec.Skipped(s, d);
			counted.statics += valid > 0;
			counted.combos += valid;
		}
		return counted;
	}
}

TEST(ComboSpec, TotalsMatchGModHeaders)
{
	auto lmgPs = Spec("lightmappedgeneric_ps30", "lightmappedgeneric_ps2x.fxc");
	EXPECT_EQ(lmgPs.DynamicCount(), 96);
	EXPECT_EQ(lmgPs.StaticCount() * lmgPs.DynamicCount(), 2717908992);

	auto vlgPs = Spec("vertexlit_and_unlit_generic_ps30", "vertexlit_and_unlit_generic_ps2x.fxc");
	EXPECT_EQ(vlgPs.DynamicCount(), 12);
	EXPECT_EQ(vlgPs.StaticCount() * vlgPs.DynamicCount(), 188743680);
}

TEST(ComboSpec, ValidCombosMatchGMod)
{
	struct Expected
	{
		const char* shader;
		const char* file;
		int dynamics;
		std::int64_t total;
		std::int64_t statics;
		std::int64_t combos;
	};
	const Expected shaders[] = {
		{"lightmappedgeneric_vs30", "lightmappedgeneric_vs20.fxc", 8, 2048, 144, 864},
		{"vertexlit_and_unlit_generic_vs30", "vertexlit_and_unlit_generic_vs20.fxc", 256, 393216, 480, 98304},
		{"vertexlit_and_unlit_generic_bump_ps30", "vertexlit_and_unlit_generic_bump_ps2x.fxc", 20, 860160, 924, 8088},
		{"vertexlit_and_unlit_generic_bump_vs30", "vertexlit_and_unlit_generic_bump_vs20.fxc", 16, 128, 8, 128},
	};
	for (const auto& expected : shaders)
	{
		auto spec = Spec(expected.shader, expected.file);
		EXPECT_EQ(spec.DynamicCount(), expected.dynamics) << expected.shader;
		EXPECT_EQ(spec.StaticCount() * spec.DynamicCount(), expected.total) << expected.shader;
		auto counted = CountValid(spec);
		EXPECT_EQ(counted.statics, expected.statics) << expected.shader;
		EXPECT_EQ(counted.combos, expected.combos) << expected.shader;
	}
}

TEST(ComboSpec, FirstVariableStepsFastest)
{
	auto spec = Spec("lightmappedgeneric_vs30", "lightmappedgeneric_vs20.fxc");
	auto first = spec.Values(1, 0);
	auto base = spec.Values(0, 0);
	EXPECT_EQ(first[0], base[0] + 1);
	for (std::size_t i = 1; i < first.size(); i++)
		EXPECT_EQ(first[i], base[i]);
}
