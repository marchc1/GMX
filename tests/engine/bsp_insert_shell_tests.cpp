#include "gmx/engine/bsp_insert_shell.h"

#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace gmx::engine;

namespace
{
	constexpr std::int32_t Solid = 0x1;
	constexpr std::int32_t Window = 0x2;
	constexpr std::int32_t PlayerClip = 0x10000;

	/// cleaf_t: contents, cluster, area and flags, first leaf brush, leaf brush count
	void PutLeaf(std::vector<std::byte>& leafs, std::size_t index, std::int32_t contents, std::uint16_t first, std::uint16_t count)
	{
		auto* leaf = leafs.data() + index * 16;
		std::memcpy(leaf, &contents, 4);
		std::int16_t cluster = -1;
		std::memcpy(leaf + 4, &cluster, 2);
		std::memcpy(leaf + 8, &first, 2);
		std::memcpy(leaf + 10, &count, 2);
	}

	std::int32_t ContentsOf(const std::vector<std::byte>& records, std::size_t index, std::size_t size)
	{
		std::int32_t contents = 0;
		std::memcpy(&contents, records.data() + index * size, 4);
		return contents;
	}
}

TEST(BspInsertShell, OpensSkyBrushesAndTheVoidOutside)
{
	// brush 0: a sky wall, 1: a solid building, 2: a player clip
	std::vector<std::byte> brushes(3 * 12);
	for (auto [index, contents] : std::array<std::pair<std::size_t, std::int32_t>, 3>{{{0, Solid}, {1, Solid}, {2, PlayerClip}}})
		std::memcpy(brushes.data() + index * 12, &contents, 4);
	std::vector<std::uint16_t> leafBrushes{0, 0, 2, 1};

	std::vector<std::byte> leafs(5 * 16);
	PutLeaf(leafs, 0, Solid, 0, 0);
	PutLeaf(leafs, 1, Solid, 0, 1);
	PutLeaf(leafs, 2, Solid | PlayerClip, 1, 2);
	PutLeaf(leafs, 3, Solid, 3, 1);
	PutLeaf(leafs, 4, Window, 0, 0);

	ShellArrays arrays{leafs.data(), 5, leafBrushes.data(), brushes.data(), 3};
	std::array<std::uint32_t, 1> sky{0};
	auto opened = OpenShell(arrays, sky);
	ASSERT_TRUE(opened) << opened.error();
	EXPECT_EQ(opened->brushes, 1u);
	EXPECT_EQ(opened->leaves, 3);

	EXPECT_EQ(ContentsOf(brushes, 0, 12), 0);
	EXPECT_EQ(ContentsOf(brushes, 1, 12), Solid);
	// outside the map
	EXPECT_EQ(ContentsOf(leafs, 0, 16), 0);
	// the sky wall's own leaf, and one it shares with a clip
	EXPECT_EQ(ContentsOf(leafs, 1, 16), 0);
	EXPECT_EQ(ContentsOf(leafs, 2, 16), PlayerClip);
	// a building's, and an empty leaf that isn't solid
	EXPECT_EQ(ContentsOf(leafs, 3, 16), Solid);
	EXPECT_EQ(ContentsOf(leafs, 4, 16), Window);
}
