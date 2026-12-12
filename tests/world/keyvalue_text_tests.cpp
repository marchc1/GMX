#include "gmx/world/keyvalue_text.h"

#include <gtest/gtest.h>

#include <string>

using namespace gmx::world;

TEST(KeyValueTree, ReadsDetailVbsp)
{
	auto root = ParseKeyValueTree("detail // the types\n{\n\t\"grass\" { density 900 group { alpha 0.5 } }\n}\n");
	ASSERT_EQ(root.children.size(), 1u);
	const auto* grass = root.children[0].Child("GRASS");
	ASSERT_NE(grass, nullptr);
	EXPECT_EQ(grass->Number("density"), 900.0);
	ASSERT_NE(grass->Child("group"), nullptr);
	EXPECT_EQ(grass->Child("group")->Number("alpha"), 0.5);
	EXPECT_FALSE(grass->Number("group"));
}

TEST(KeyValueTree, DeepNestingIsLeftOut)
{
	std::string text = "top { shallow 1 ";
	for (int i = 0; i < 200000; ++i)
		text += "a { ";
	text += "inside 2 ";
	for (int i = 0; i < 200000; ++i)
		text += "} ";
	text += "after 3 }";
	auto root = ParseKeyValueTree(text);
	ASSERT_EQ(root.children.size(), 1u);
	EXPECT_EQ(root.children[0].Number("shallow"), 1.0);
	EXPECT_EQ(root.children[0].Number("after"), 3.0);

	// unclosed, as a cut file is
	auto cut = ParseKeyValueTree(std::string(100000, '{'));
	EXPECT_LE(cut.children.size(), 1u);
}
