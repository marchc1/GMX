#pragma once

#include "gmx/level/level.h"

#include <gtest/gtest.h>

#include <memory>
#include <vector>

// A small map for the level tests

namespace gmx::level::test
{
	/// A cube from (0, 0, 0) to (64, 64, 64) in tile (0, 0, 0), flat ground at height -100 over the columns from -1 to 0 on
	/// x and y, and a sea up to -50
	inline std::shared_ptr<gmx::level::Level> MakeLevel()
	{
		gmxmap::Map map;
		gmxmap::StringTable strings;
		gmxmap::Material material{};
		material.name = strings.Add("concrete/concretefloor001a");
		material.surfaceProp = strings.Add("concrete");
		map.lumps[gmxmap::MaterialsLump].data = gmxmap::BytesOf(std::vector<gmxmap::Material>{material});

		gmxmap::HullData data;
		for (int corner = 0; corner < 8; ++corner)
			data.vertices.push_back({{corner & 1 ? 64.0f : 0.0f, corner & 2 ? 64.0f : 0.0f, corner & 4 ? 64.0f : 0.0f}});
		data.planes = {{{1, 0, 0}, 64, 0}, {{-1, 0, 0}, 0, 0}, {{0, 1, 0}, 64, 0}, {{0, -1, 0}, 0, 0}, {{0, 0, 1}, 64, 0},
			{{0, 0, -1}, 0, 0}};
		map.lumps[gmxmap::HullDataLump].data = gmxmap::WriteHullData(data);
		gmxmap::Hull hull{0, 8, 0, 6, gmxmap::ContentsSolid, 0};
		map.lumps[gmxmap::HullsLump].data = gmxmap::BytesOf(std::vector<gmxmap::Hull>{hull});
		map.lumps[gmxmap::PiecesLump].data = gmxmap::BytesOf(std::vector<gmxmap::Piece>{{0, gmxmap::NoIndex}});

		gmxmap::Tile tile{};
		tile.pieceCount = 1;
		tile.lodNode = gmxmap::NoIndex;
		for (int axis = 0; axis < 3; ++axis)
			tile.boundsMax[axis] = 64.0f;
		map.lumps[gmxmap::TilesLump].data = gmxmap::BytesOf(std::vector<gmxmap::Tile>{tile});

		gmxmap::World world{};
		world.tileSize = 8192.0;
		world.heightSpacing = 512.0;
		world.heightScale = 1.0;
		world.heightOffset = -100.0;
		world.samplesPerColumn = 17;
		world.tileCount = 1;
		world.columnCount = 4;
		world.seaCount = 1;
		map.lumps[gmxmap::WorldLump].data = gmxmap::BytesOf(std::vector<gmxmap::World>{world});

		std::vector<gmxmap::Column> columns;
		gmxmap::Bytes samples;
		gmxmap::ColumnSamples flat;
		flat.heights.assign(17 * 17, 0);
		flat.blend.assign(17 * 17 * 3, 0);
		flat.holes.assign((17 * 17 + 7) / 8, 0);
		for (int y = -1; y <= 0; ++y)
		{
			for (int x = -1; x <= 0; ++x)
			{
				gmxmap::Column column{};
				column.index[0] = x;
				column.index[1] = y;
				column.dataOffset = 4 * sizeof(gmxmap::Column) + samples.size();
				columns.push_back(column);
				gmxmap::WriteColumnSamples(flat, samples);
			}
		}
		auto columnLump = gmxmap::BytesOf(columns);
		columnLump.insert(columnLump.end(), samples.begin(), samples.end());
		map.lumps[gmxmap::ColumnsLump].data = columnLump;

		gmxmap::Sea sea{};
		sea.surface = -50.0;
		sea.bottom = -1000.0;
		sea.areaMin[0] = sea.areaMin[1] = -1e6;
		sea.areaMax[0] = sea.areaMax[1] = 1e6;
		sea.surfaceMaterial = 0;
		sea.undersideMaterial = gmxmap::NoIndex;
		sea.contents = gmxmap::ContentsWater;
		map.lumps[gmxmap::SeasLump].data = gmxmap::BytesOf(std::vector<gmxmap::Sea>{sea});
		map.lumps[gmxmap::StringsLump].data = strings.Write();

		auto level = gmx::level::Level::Load("test", map);
		EXPECT_TRUE(level.has_value()) << (level ? "" : level.error());
		return level ? *level : nullptr;
	}

}
