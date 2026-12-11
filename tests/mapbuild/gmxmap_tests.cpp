#include "../../tools/mapbuild/common/gmxmaplib.h"

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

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
		{
			EXPECT_LT(header.lumps[i].offset, header.lumps[gmxmap::StockPakfileLump].offset) << i;
		}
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

TEST(GmxMap, RewriteReplacesTheLumpsAndKeepsTheRest)
{
	auto stub = MakeStub();
	std::array<gmxmap::Lump, gmxmap::LumpCount> lumps{};
	lumps[gmxmap::PvsLump].data = {1, 2, 3};
	lumps[gmxmap::MaterialsLump].data = {9, 9};
	gmxmap::Bytes file;
	std::string error;
	ASSERT_TRUE(gmxmap::Attach(stub, lumps, file, &error)) << error;

	lumps[gmxmap::PvsLump].data = {4, 5};
	lumps[gmxmap::LightmapsLump].data = {6, 7, 8};
	// too short to pack smaller: it goes in as it is
	lumps[gmxmap::LightmapsLump].compress = true;
	gmxmap::Bytes rewritten;
	ASSERT_TRUE(gmxmap::Rewrite(file, lumps, rewritten, &error)) << error;
	EXPECT_FALSE(gmxmap::Rewrite(stub, lumps, rewritten, &error));
	ASSERT_TRUE(gmxmap::Rewrite(file, lumps, rewritten, &error)) << error;

	gmxmap::Map map;
	ASSERT_TRUE(gmxmap::Load(rewritten.data(), rewritten.size(), map, &error)) << error;
	EXPECT_EQ(map.lumps[gmxmap::PvsLump].data, (gmxmap::Bytes{4, 5}));
	EXPECT_EQ(map.lumps[gmxmap::MaterialsLump].data, (gmxmap::Bytes{9, 9}));
	EXPECT_EQ(map.lumps[gmxmap::LightmapsLump].data, (gmxmap::Bytes{6, 7, 8}));
	EXPECT_EQ(LumpText(rewritten, 1), "planes!!");
	EXPECT_EQ(LumpText(rewritten, gmxmap::StockPakfileLump), "PK zip bytes");
	// one directory: the old one is dropped
	auto header = HeaderOf(rewritten);
	std::int32_t entries = 0;
	std::memcpy(&entries, rewritten.data() + header.lumps[gmxmap::StockGameLump].offset, 4);
	EXPECT_EQ(entries, 2);
}

TEST(GmxMap, ChunkedLumpsDecompress)
{
	// "abcdefghij" in chunks of 4, each LZMA as Valve's glue writes it
	const std::vector<gmxmap::Bytes> chunks = {
		{0x4c, 0x5a, 0x4d, 0x41, 0x04, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x5d, 0x00, 0x00, 0x00, 0x01, 0x00, 0x30, 0x98, 0x88, 0x98, 0x39,
			0x96, 0x37, 0x53},
		{0x4c, 0x5a, 0x4d, 0x41, 0x04, 0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x5d, 0x00, 0x00, 0x00, 0x01, 0x00, 0x32, 0x99, 0x89, 0x29, 0x3c,
			0x06, 0x6c, 0x00},
		{0x4c, 0x5a, 0x4d, 0x41, 0x02, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x5d, 0x00, 0x00, 0x00, 0x01, 0x00, 0x34, 0x9a, 0x7c, 0x00, 0x00,
			0x00},
	};
	gmxmap::ChunkedHeader chunked{4, chunks.size()};
	gmxmap::Bytes data(sizeof(chunked));
	std::memcpy(data.data(), &chunked, sizeof(chunked));
	for (const auto& chunk : chunks)
	{
		std::uint64_t length = chunk.size();
		data.insert(data.end(), reinterpret_cast<const std::uint8_t*>(&length), reinterpret_cast<const std::uint8_t*>(&length) + sizeof(length));
	}
	for (const auto& chunk : chunks)
		data.insert(data.end(), chunk.begin(), chunk.end());

	// written as it is, then marked as chunks
	std::array<gmxmap::Lump, gmxmap::LumpCount> lumps{};
	lumps[gmxmap::LightmapsLump].data = data;
	gmxmap::Bytes file;
	std::string error;
	ASSERT_TRUE(gmxmap::Attach(MakeStub(), lumps, file, &error)) << error;
	auto header = HeaderOf(file);
	auto gameAt = static_cast<std::size_t>(header.lumps[gmxmap::StockGameLump].offset);
	std::int32_t count = 0;
	std::memcpy(&count, file.data() + gameAt, 4);
	std::size_t directoryAt = 0;
	for (std::int32_t i = 0; i < count; ++i)
	{
		gmxmap::GameLumpEntry entry;
		std::memcpy(&entry, file.data() + gameAt + 4 + i * sizeof(entry), sizeof(entry));
		if (entry.id == gmxmap::DirectoryId)
			directoryAt = static_cast<std::size_t>(entry.offset);
	}
	ASSERT_NE(directoryAt, 0u);
	gmxmap::Directory directory;
	std::memcpy(&directory, file.data() + directoryAt, sizeof(directory));
	auto& entry = directory.lumps[gmxmap::LightmapsLump];
	entry.flags |= gmxmap::LumpCompressed | gmxmap::LumpChunked;
	entry.fullLength = 10;
	std::memcpy(file.data() + directoryAt, &directory, sizeof(directory));

	gmxmap::Map map;
	ASSERT_TRUE(gmxmap::Load(file.data(), file.size(), map, &error)) << error;
	const std::string expected = "abcdefghij";
	EXPECT_EQ(map.lumps[gmxmap::LightmapsLump].data, gmxmap::Bytes(expected.begin(), expected.end()));
	// a rewrite packs it again, and leaves the rest as they came
	EXPECT_TRUE(map.lumps[gmxmap::LightmapsLump].compress);
	EXPECT_FALSE(map.lumps[gmxmap::MaterialsLump].compress);

	// kept as it's stored, it reads the same later
	gmxmap::StoredLump stored;
	ASSERT_TRUE(gmxmap::StoredLumpOf(file.data(), file.size(), gmxmap::LightmapsLump, stored, &error)) << error;
	EXPECT_EQ(stored.data, data);
	gmxmap::Bytes unpacked;
	ASSERT_TRUE(gmxmap::Unpack(stored, unpacked, &error)) << error;
	EXPECT_EQ(unpacked, gmxmap::Bytes(expected.begin(), expected.end()));

	// a length the chunks don't fill
	entry.fullLength = 11;
	std::memcpy(file.data() + directoryAt, &directory, sizeof(directory));
	EXPECT_FALSE(gmxmap::Load(file.data(), file.size(), map, &error));
}

TEST(GmxMap, PackedLumpsRoundTrip)
{
	// two chunks, the second short
	gmxmap::Bytes data(gmxmap::ChunkLength + 1000);
	for (std::size_t i = 0; i < data.size(); ++i)
		data[i] = static_cast<std::uint8_t>(i * 7 % 251);
	std::array<gmxmap::Lump, gmxmap::LumpCount> lumps{};
	lumps[gmxmap::VerticesLump].data = data;
	lumps[gmxmap::VerticesLump].compress = true;
	gmxmap::Bytes file;
	std::string error;
	ASSERT_TRUE(gmxmap::Attach(MakeStub(), lumps, file, &error)) << error;
	EXPECT_LT(file.size(), data.size() / 10);

	gmxmap::StoredLump stored;
	ASSERT_TRUE(gmxmap::StoredLumpOf(file.data(), file.size(), gmxmap::VerticesLump, stored, &error)) << error;
	EXPECT_EQ(stored.entry.flags, gmxmap::LumpCompressed | gmxmap::LumpChunked | gmxmap::LumpZstd);
	gmxmap::Map map;
	ASSERT_TRUE(gmxmap::Load(file.data(), file.size(), map, &error)) << error;
	EXPECT_TRUE(map.lumps[gmxmap::VerticesLump].data == data);
}

TEST(GmxMap, LightmapsRoundTrip)
{
	gmxmap::Lightmaps lightmaps;
	gmxmap::Lightmap column;
	column.width = 3;
	column.height = 2;
	column.styles = {0, 5, gmxmap::NoStyle, gmxmap::NoStyle};
	for (int i = 0; i < 2 * 3 * 2; ++i)
		column.luxels.push_back({static_cast<std::uint8_t>(i), 1, 2, -3});
	lightmaps.columns.push_back(column);
	lightmaps.columns.emplace_back();
	gmxmap::Lightmap mesh;
	mesh.width = 2;
	mesh.height = 2;
	mesh.styles[0] = 0;
	mesh.bumped = true;
	mesh.luxels.assign(4 * 4, {10, 20, 30, 1});
	lightmaps.meshes.push_back(mesh);

	EXPECT_EQ(column.StyleCount(), 2);
	EXPECT_EQ(mesh.MapCount(), 4);
	auto lump = gmxmap::WriteLightmaps(lightmaps);
	gmxmap::Lightmaps back;
	std::string error;
	ASSERT_TRUE(gmxmap::ReadLightmaps(lump, back, &error)) << error;
	ASSERT_EQ(back.columns.size(), 2u);
	ASSERT_EQ(back.meshes.size(), 1u);
	EXPECT_EQ(back.columns[0].styles, column.styles);
	ASSERT_EQ(back.columns[0].luxels.size(), column.luxels.size());
	EXPECT_EQ(back.columns[0].luxels[7].r, 7);
	EXPECT_EQ(back.columns[0].luxels[7].exponent, -3);
	EXPECT_TRUE(back.columns[1].luxels.empty());
	EXPECT_EQ(back.columns[1].StyleCount(), 0);
	EXPECT_TRUE(back.meshes[0].bumped);
	EXPECT_EQ(back.meshes[0].luxels.size(), 16u);

	lump.resize(lump.size() - 4);
	EXPECT_FALSE(gmxmap::ReadLightmaps(lump, back, &error));
}

TEST(GmxMap, InstanceLightRoundTrip)
{
	gmxmap::InstanceLight light(3);
	light[0] = {{1, 2, 3, 0}, {4, 5, 6, -1}};
	light[2] = {{7, 8, 9, 2}};
	auto lump = gmxmap::WriteInstanceLight(light);
	gmxmap::InstanceLight back;
	std::string error;
	ASSERT_TRUE(gmxmap::ReadInstanceLight(lump, back, &error)) << error;
	ASSERT_EQ(back.size(), 3u);
	ASSERT_EQ(back[0].size(), 2u);
	EXPECT_EQ(back[0][1].g, 5);
	EXPECT_EQ(back[0][1].exponent, -1);
	EXPECT_TRUE(back[1].empty());
	EXPECT_EQ(back[2][0].b, 9);
}

TEST(GmxMap, AmbientRoundTrip)
{
	gmxmap::Ambient ambient;
	ambient.cells.push_back({{-1, 2, 0}, 0, 2});
	ambient.samples.resize(2);
	ambient.samples[1].position[2] = 65535;
	ambient.samples[1].cube[5] = {1, 2, 3, -4};
	auto lump = gmxmap::WriteAmbient(ambient);
	gmxmap::Ambient back;
	std::string error;
	ASSERT_TRUE(gmxmap::ReadAmbient(lump, back, &error)) << error;
	ASSERT_EQ(back.cells.size(), 1u);
	EXPECT_EQ(back.cells[0].index[0], -1);
	EXPECT_EQ(back.cells[0].sampleCount, 2u);
	ASSERT_EQ(back.samples.size(), 2u);
	EXPECT_EQ(back.samples[1].position[2], 65535);
	EXPECT_EQ(back.samples[1].cube[5].exponent, -4);

	ambient.cells[0].sampleCount = 3;
	EXPECT_FALSE(gmxmap::ReadAmbient(gmxmap::WriteAmbient(ambient), back, &error));
}
