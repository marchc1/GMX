#include "../../tools/mapbuild/common/gmxmaplib.h"

#include <gtest/gtest.h>

#include <cstring>
#include <string>

namespace
{
	/// A stock BSP with an entity lump, a game lump holding one entry, a planes lump and a pakfile
	gmxmap::Bytes MakeStub()
	{
		gmxmap::Bytes file(sizeof(gmxmap::StockHeader));
		gmxmap::StockHeader header{};
		header.ident = gmxmap::StockIdent;
		header.version = gmxmap::StockVersion;
		header.mapRevision = 7;
		auto add = [&](int lump, const std::string& data) {
			header.lumps[lump].offset = static_cast<std::int32_t>(file.size());
			header.lumps[lump].length = static_cast<std::int32_t>(data.size());
			file.insert(file.end(), data.begin(), data.end());
			while (file.size() % 4)
				file.push_back(0);
		};
		add(gmxmap::StockEntitiesLump, std::string("{\n\"classname\" \"worldspawn\"\n}\n", 31) + std::string(1, '\0'));
		add(1, "planes!!");
		// the game lump: one entry, its data right after the list
		auto gameAt = file.size();
		std::int32_t count = 1;
		gmxmap::GameLumpEntry entry{('s' << 24) | ('p' << 16) | ('r' << 8) | 'p', 0, 10,
			static_cast<std::int32_t>(gameAt + 4 + sizeof(gmxmap::GameLumpEntry)), 4};
		std::string game(4 + sizeof(entry) + 4, '\0');
		std::memcpy(game.data(), &count, 4);
		std::memcpy(game.data() + 4, &entry, sizeof(entry));
		std::memcpy(game.data() + 4 + sizeof(entry), "sprp", 4);
		add(gmxmap::StockGameLump, game);
		header.lumps[gmxmap::StockGameLump].version = 0;
		add(gmxmap::StockPakfileLump, "PK zip bytes");
		std::memcpy(file.data(), &header, sizeof(header));
		return file;
	}

	gmxmap::StockHeader HeaderOf(const gmxmap::Bytes& file)
	{
		gmxmap::StockHeader header;
		std::memcpy(&header, file.data(), sizeof(header));
		return header;
	}

	std::string LumpText(const gmxmap::Bytes& file, int lump)
	{
		auto header = HeaderOf(file);
		return std::string(reinterpret_cast<const char*>(file.data()) + header.lumps[lump].offset,
			static_cast<std::size_t>(header.lumps[lump].length));
	}
}

TEST(GmxMap, AttachedLumpsReadBack)
{
	auto stub = MakeStub();
	EXPECT_FALSE(gmxmap::HasDirectory(stub.data(), stub.size()));

	std::array<gmxmap::Lump, gmxmap::LumpCount> lumps{};
	gmxmap::World world{};
	world.tileSize = 8192.0;
	world.tileCount = 3;
	lumps[gmxmap::WorldLump].data = gmxmap::BytesOf(std::vector<gmxmap::World>{world});
	lumps[gmxmap::PvsLump].data = {1, 2, 3};
	lumps[gmxmap::PvsLump].version = 4;

	gmxmap::Bytes file;
	std::string error;
	ASSERT_TRUE(gmxmap::Attach(stub, lumps, file, &error)) << error;
	EXPECT_TRUE(gmxmap::HasDirectory(file.data(), file.size()));

	gmxmap::Map map;
	ASSERT_TRUE(gmxmap::Load(file.data(), file.size(), map, &error)) << error;
	EXPECT_EQ(map.entities, "{\n\"classname\" \"worldspawn\"\n}\n");
	auto worlds = gmxmap::RecordsOf<gmxmap::World>(map.lumps[gmxmap::WorldLump].data);
	ASSERT_EQ(worlds.size(), 1u);
	EXPECT_EQ(worlds[0].tileSize, 8192.0);
	EXPECT_EQ(worlds[0].tileCount, 3u);
	EXPECT_EQ(map.lumps[gmxmap::PvsLump].data, (gmxmap::Bytes{1, 2, 3}));
	EXPECT_EQ(map.lumps[gmxmap::PvsLump].version, 4u);
	EXPECT_TRUE(map.lumps[gmxmap::TilesLump].data.empty());
}

TEST(GmxMap, StockLumpsSurviveAndThePakfileStaysLast)
{
	auto stub = MakeStub();
	std::array<gmxmap::Lump, gmxmap::LumpCount> lumps{};
	lumps[gmxmap::StringsLump].data.assign(100, 9);
	gmxmap::Bytes file;
	std::string error;
	ASSERT_TRUE(gmxmap::Attach(stub, lumps, file, &error)) << error;

	auto header = HeaderOf(file);
	EXPECT_EQ(header.version, gmxmap::StockVersion);
	EXPECT_EQ(header.mapRevision, 7);
	EXPECT_EQ(LumpText(file, 1), "planes!!");
	EXPECT_EQ(LumpText(file, gmxmap::StockPakfileLump), "PK zip bytes");
	EXPECT_EQ(static_cast<std::size_t>(header.lumps[gmxmap::StockPakfileLump].offset + header.lumps[gmxmap::StockPakfileLump].length),
		file.size());
	for (int i = 0; i < gmxmap::StockLumpCount; ++i)
	{
		if (i != gmxmap::StockPakfileLump && header.lumps[i].length > 0)
			EXPECT_LT(header.lumps[i].offset, header.lumps[gmxmap::StockPakfileLump].offset) << i;
	}

	// the stub's own game lump entry moved, its data with it
	std::int32_t count = 0;
	std::memcpy(&count, file.data() + header.lumps[gmxmap::StockGameLump].offset, 4);
	ASSERT_EQ(count, 2);
	gmxmap::GameLumpEntry first;
	std::memcpy(&first, file.data() + header.lumps[gmxmap::StockGameLump].offset + 4, sizeof(first));
	EXPECT_EQ(std::string(reinterpret_cast<const char*>(file.data()) + first.offset, 4), "sprp");
	EXPECT_EQ(first.version, 10);
}

TEST(GmxMap, AttachingTwiceIsRefused)
{
	auto stub = MakeStub();
	std::array<gmxmap::Lump, gmxmap::LumpCount> lumps{};
	gmxmap::Bytes once;
	gmxmap::Bytes twice;
	std::string error;
	ASSERT_TRUE(gmxmap::Attach(stub, lumps, once, &error)) << error;
	EXPECT_FALSE(gmxmap::Attach(once, lumps, twice, &error));
}

TEST(GmxMap, ProbeSizeCoversTheGameLumpEntries)
{
	gmxmap::Bytes file;
	std::string error;
	std::array<gmxmap::Lump, gmxmap::LumpCount> lumps{};
	ASSERT_TRUE(gmxmap::Attach(MakeStub(), lumps, file, &error)) << error;
	auto probe = gmxmap::DirectoryProbeSize(file.data(), sizeof(gmxmap::StockHeader));
	ASSERT_GT(probe, sizeof(gmxmap::StockHeader));
	ASSERT_LE(probe, file.size());
	EXPECT_TRUE(gmxmap::HasDirectory(file.data(), probe));
}

TEST(GmxMap, StringsAndHullDataRoundTrip)
{
	gmxmap::StringTable table;
	EXPECT_EQ(table.Add("concrete"), 0u);
	EXPECT_EQ(table.Add("nature/blendgrass"), 1u);
	EXPECT_EQ(table.Add("concrete"), 0u);
	std::vector<std::string> strings;
	std::string error;
	ASSERT_TRUE(gmxmap::ReadStrings(table.Write(), strings, &error)) << error;
	EXPECT_EQ(strings, (std::vector<std::string>{"concrete", "nature/blendgrass"}));

	gmxmap::HullData hulls;
	hulls.vertices = {{{1, 2, 3}}, {{4, 5, 6}}};
	hulls.planes = {{{0, 0, 1}, 64, 2}};
	gmxmap::HullData back;
	ASSERT_TRUE(gmxmap::ReadHullData(gmxmap::WriteHullData(hulls), back, &error)) << error;
	ASSERT_EQ(back.vertices.size(), 2u);
	EXPECT_EQ(back.vertices[1].position[2], 6.0f);
	ASSERT_EQ(back.planes.size(), 1u);
	EXPECT_EQ(back.planes[0].distance, 64.0f);
	EXPECT_EQ(back.planes[0].material, 2u);
}

TEST(GmxMap, NormalsPackToTenBitsEach)
{
	float x = 0, y = 0, z = 0;
	gmxmap::UnpackNormal(gmxmap::PackNormal(0.0f, 0.6f, -0.8f), x, y, z);
	EXPECT_NEAR(x, 0.0f, 0.002f);
	EXPECT_NEAR(y, 0.6f, 0.002f);
	EXPECT_NEAR(z, -0.8f, 0.002f);
}
