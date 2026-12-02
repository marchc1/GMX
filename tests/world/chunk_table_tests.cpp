#include "gmx/world/chunk_table.h"
#include "gmx/world/world.h"

#include "gmxbsplib.h"

#include <gtest/gtest.h>

#include <map>
#include <string>

using namespace gmx;
using namespace gmx::world;

namespace
{
	constexpr partition::Bounds City{{-13313.0, -13313.0, -11793.0}, {13313.0, 13313.0, 6145.0}};

	class FakeCatalog final : public BspInsertCatalog
	{
	public:
		std::expected<partition::Bounds, std::string> BoundsOf(std::string_view map) const override
		{
			if (map == "gm_bigcity")
				return City;
			if (map == "gm_broken")
				return partition::Bounds{{-100.0, -100.0, -100.0}, {100.0, 100.0, 100.0}};
			return std::unexpected("not here");
		}
	};

	class FakePiece final : public CollisionPiece
	{
	public:
		explicit FakePiece(const partition::Bounds& bounds) : bounds_(bounds) {}
		const partition::Bounds& Bounds() const override { return bounds_; }

	private:
		partition::Bounds bounds_;
	};

	class FakeSource final : public PieceSource
	{
	public:
		std::map<std::string, int> made;

		std::expected<std::shared_ptr<const CollisionPiece>, std::string> BspInsertCollision(const BspInsertPlacement& bspInsert) override
		{
			++made[bspInsert.id];
			if (bspInsert.map == "gm_broken")
				return std::unexpected("broken");
			return std::make_shared<FakePiece>(bspInsert.bounds);
		}

		std::expected<GeneratedMap, std::string> Generated(const ChunkContent& content, const math::Vector3d&, const SkyLight*) override
		{
			generated += static_cast<int>(content.brushes.size() + content.mesh.triangles.size());
			return GeneratedMap{"generated", {{0.0, 0.0, 0.0}, {8192.0, 8192.0, 8192.0}}};
		}

		int generated = 0;
	};

	std::shared_ptr<const World> WorldFrom(std::string_view lump, std::string_view entities = {})
	{
		gmxbsp::Map map;
		gmxbsp::Bytes text(lump.begin(), lump.end());
		text.push_back(0);
		map.gmxLumps[WorldLump].data = text;
		gmxbsp::Bytes entityText(entities.begin(), entities.end());
		entityText.push_back(0);
		map.stock[0].data = entityText;
		FakeCatalog catalog;
		auto world = WorldOf("gmx_test", map, &catalog);
		EXPECT_TRUE(world) << (world ? "" : world.error());
		return world ? *world : nullptr;
	}

	constexpr std::string_view Grid = "{\n\"classname\" \"gmx_world\"\n}\n"
									  "{\n\"classname\" \"gmx_layer\"\n\"name\" \"cities\"\n\"generator\" \"island_grid\"\n"
									  "\"map\" \"gm_bigcity\"\n\"spacing\" \"26626 26626 0\"\n\"count\" \"5 5 1\"\n}\n";
}

TEST(ChunkTable, AnBspInsertIsOnePieceInEveryChunkItOverlaps)
{
	auto world = WorldFrom(Grid);
	ASSERT_TRUE(world);
	FakeSource source;
	ChunkTable table(world, source);
	// the eight chunks around the first city's middle
	math::Vector3d viewer{0.0, 0.0, 0.0};
	table.Update(std::span(&viewer, 1), 4096.0, 4096.0);
	auto snapshot = table.Snapshot();
	EXPECT_EQ(snapshot->chunks.size(), 8u);
	ASSERT_EQ(snapshot->pieces.size(), 1u);
	EXPECT_EQ(source.made["cities/0,0,0"], 1);
	for (const auto& [key, chunk] : snapshot->chunks)
	{
		ASSERT_EQ(chunk->collision.size(), 1u);
		EXPECT_EQ(chunk->collision[0], snapshot->pieces[0]);
	}
}

TEST(ChunkTable, EmptyChunksArentKept)
{
	auto world = WorldFrom(Grid);
	ASSERT_TRUE(world);
	FakeSource source;
	ChunkTable table(world, source);
	// high above every city
	math::Vector3d viewer{0.0, 0.0, 200000.0};
	table.Update(std::span(&viewer, 1), 16384.0, 8192.0);
	EXPECT_TRUE(table.Snapshot()->chunks.empty());
	EXPECT_TRUE(source.made.empty());
}

TEST(ChunkTable, LeavingDropsChunksPastTheMargin)
{
	auto world = WorldFrom(Grid);
	ASSERT_TRUE(world);
	FakeSource source;
	ChunkTable table(world, source);
	math::Vector3d viewer{0.0, 0.0, 0.0};
	table.Update(std::span(&viewer, 1), 4096.0, 4096.0);
	std::weak_ptr<const CollisionPiece> first = table.Snapshot()->pieces[0];

	// just into the second city: the first is still in reach
	viewer = {15313.0, 0.0, 0.0};
	table.Update(std::span(&viewer, 1), 4096.0, 4096.0);
	EXPECT_EQ(table.Snapshot()->pieces.size(), 2u);

	// in the third: the first is gone, and nothing holds it
	viewer = {2.0 * 26626.0, 0.0, 0.0};
	table.Update(std::span(&viewer, 1), 4096.0, 4096.0);
	EXPECT_TRUE(first.expired());
	EXPECT_EQ(table.Snapshot()->pieces.size(), 1u);
	for (const auto& [key, chunk] : table.Snapshot()->chunks)
		EXPECT_GE(ChunkBounds(key, world->chunkSize).max.x, viewer.x - 8192.0);

	// coming back makes it again
	viewer = {0.0, 0.0, 0.0};
	table.Update(std::span(&viewer, 1), 4096.0, 4096.0);
	EXPECT_EQ(source.made["cities/0,0,0"], 2);
}

TEST(ChunkTable, OldSnapshotsKeepTheirPieces)
{
	auto world = WorldFrom(Grid);
	ASSERT_TRUE(world);
	FakeSource source;
	ChunkTable table(world, source);
	math::Vector3d viewer{0.0, 0.0, 0.0};
	table.Update(std::span(&viewer, 1), 4096.0, 4096.0);
	auto held = table.Snapshot();
	viewer = {4.0 * 26626.0, 0.0, 0.0};
	table.Update(std::span(&viewer, 1), 4096.0, 4096.0);
	ASSERT_EQ(held->pieces.size(), 1u);
	EXPECT_EQ(held->pieces[0]->Bounds().min.x, City.min.x);
	int touched = 0;
	held->ForEachPieceTouching({{0.0, 0.0, 0.0}, {1.0, 1.0, 1.0}}, [&](const CollisionPiece&) { ++touched; });
	EXPECT_EQ(touched, 1);
}

TEST(ChunkTable, FailedBspInsertsArentTriedAgain)
{
	auto world = WorldFrom("{\n\"classname\" \"gmx_world\"\n}\n{\n\"classname\" \"gmx_island\"\n\"map\" \"gm_broken\"\n\"name\" \"bad\"\n}\n");
	ASSERT_TRUE(world);
	FakeSource source;
	ChunkTable table(world, source);
	math::Vector3d viewer{0.0, 0.0, 0.0};
	table.Update(std::span(&viewer, 1), 16384.0, 8192.0);
	viewer = {1.0, 0.0, 0.0};
	table.Update(std::span(&viewer, 1), 16384.0, 8192.0);
	EXPECT_EQ(source.made["bad"], 1);
	ASSERT_EQ(table.Failures().size(), 1u);
	EXPECT_EQ(table.Failures().begin()->second, "broken");
	EXPECT_TRUE(table.Snapshot()->pieces.empty());
}

TEST(ChunkTable, RangeFromTheWorldOrItsFog)
{
	auto fog = WorldFrom(Grid, "{\n\"classname\" \"env_fog_controller\"\n\"fogend\" \"30000\"\n}\n");
	ASSERT_TRUE(fog);
	EXPECT_EQ(fog->range, 30000.0);
	auto set = WorldFrom("{\n\"classname\" \"gmx_world\"\n\"range\" \"50000\"\n}\n",
		"{\n\"classname\" \"env_fog_controller\"\n\"fogend\" \"30000\"\n}\n");
	ASSERT_TRUE(set);
	EXPECT_EQ(set->range, 50000.0);
	auto none = WorldFrom(Grid);
	ASSERT_TRUE(none);
	EXPECT_EQ(none->range, DefaultRange);
}

TEST(ChunkTable, DistanceToABox)
{
	partition::Bounds box{{0.0, 0.0, 0.0}, {10.0, 10.0, 10.0}};
	EXPECT_EQ(DistanceTo(box, {5.0, 5.0, 5.0}), 0.0);
	EXPECT_EQ(DistanceTo(box, {13.0, 14.0, 5.0}), 5.0);
}

TEST(ChunkTable, GeneratedContentIsABspInsertAndCollidersLoadIt)
{
	auto world = WorldFrom("{\n\"classname\" \"gmx_world\"\n}\n{\n\"classname\" \"gmx_layer\"\n\"generator\" \"flat\"\n"
						   "\"height\" \"0\"\n\"material\" \"gm_construct/flatgrass\"\n}\n");
	ASSERT_TRUE(world);
	FakeSource source;
	ChunkTable table(world, source);
	// no viewer near, one collider resting on the ground far out
	math::Vector3d collider{1000000.0, 4096.0, 10.0};
	table.Update({}, 16384.0, 8192.0, std::span(&collider, 1), world->chunkSize);
	auto snapshot = table.Snapshot();
	ASSERT_FALSE(snapshot->chunks.empty());
	EXPECT_GT(source.generated, 0);
	for (const auto& [key, chunk] : snapshot->chunks)
	{
		ASSERT_TRUE(chunk->generated != nullptr);
		ASSERT_EQ(chunk->collision.size(), 1u);
		EXPECT_EQ(chunk->collision[0], chunk->generated);
		auto bounds = ChunkBounds(key, world->chunkSize);
		EXPECT_EQ(chunk->collision[0]->Bounds().min.x, bounds.min.x);
	}
	EXPECT_EQ(source.made.count("chunk 122,0,-1"), 1u);
}
