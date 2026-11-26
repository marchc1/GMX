#include "../../tools/mapbuild/common/gmxbsp.h"

#include <gtest/gtest.h>

#include <cstring>

// gmxbsp.h's static_asserts run with every GMX build; these check the header's bytes as a file sees them

TEST(GmxBspLayout, HeaderFieldsLandWhereTheFormatSays)
{
	gmxbsp::Header header{};
	header.ident = gmxbsp::Ident;
	header.version = gmxbsp::Version;
	header.gmxVersion = gmxbsp::Revision;
	header.gmxHeaderSize = gmxbsp::GmxHeaderSize;
	header.coreMins[0] = -8589934592.0;
	header.gmxLumps[gmxbsp::LightingLayersLump].offset = 0x123456789ABCLL;
	header.gmxLumps[gmxbsp::LightingLayersLump].replaces = -1;

	const auto* bytes = reinterpret_cast<const unsigned char*>(&header);
	EXPECT_EQ(std::memcmp(bytes, "VBSP", 4), 0);
	EXPECT_EQ(std::memcmp(bytes + 4, "GMX\0", 4), 0);

	std::int32_t revision = 0;
	std::memcpy(&revision, bytes + 0x40C, 4);
	EXPECT_EQ(revision, 1);

	double coreMin = 0;
	std::memcpy(&coreMin, bytes + 0x418, 8);
	EXPECT_EQ(coreMin, -8589934592.0);

	std::int64_t offset = 0;
	std::memcpy(&offset, bytes + 0x448, 8);
	EXPECT_EQ(offset, 0x123456789ABCLL);
	std::int32_t replaces = 0;
	std::memcpy(&replaces, bytes + 0x448 + 24, 4);
	EXPECT_EQ(replaces, -1);
}

TEST(GmxBspLayout, LumpVersionsCantBeMistakenForStockOnes)
{
	// stock lump versions are 0 to 2, and the engine reads the header in L4D2 order past 1000
	EXPECT_GT(gmxbsp::GmxLumpVersion, 2);
	EXPECT_LT(gmxbsp::GmxLumpVersion, 1000);
	EXPECT_EQ(gmxbsp::StaticPropsVersion, 0x100 + 10);
	EXPECT_EQ(gmxbsp::DetailPropsVersion, 0x100 + 4);
}
