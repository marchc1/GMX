#pragma once

#include "gmx/level/level.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <memory>
#include <vector>

// A small map for the level tests

namespace gmx::level::test
{
	/// A cube from (0, 0, 0) to (64, 64, 64) in tile (0, 0, 0), flat ground at height -100 over the columns from -1 to 0 on
	/// x and y, and a sea up to -50. With ramp, a colliding mesh too: a square from x and y 1000 to 1200, rising from 0 at
	/// y 1000 to 100 at y 1200
	inline gmxmap::Map MakeMap(bool ramp = false)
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
		if (ramp)
		{
			auto up = gmxmap::PackNormal(0.0f, -0.4472136f, 0.8944272f);
			std::vector<gmxmap::Vertex> vertices{{{1000, 1000, 0}, up}, {{1200, 1000, 0}, up}, {{1200, 1200, 100}, up}, {{1000, 1200, 100}, up}};
			// clockwise from above
			std::vector<std::uint32_t> indices{0, 3, 2, 0, 2, 1};
			gmxmap::Mesh mesh{};
			mesh.vertexCount = 4;
			mesh.indexCount = 6;
			mesh.flags = gmxmap::MeshCollides;
			map.lumps[gmxmap::VerticesLump].data = gmxmap::BytesOf(vertices);
			map.lumps[gmxmap::IndicesLump].data = gmxmap::BytesOf(indices);
			map.lumps[gmxmap::MeshesLump].data = gmxmap::BytesOf(std::vector<gmxmap::Mesh>{mesh});
			tile.meshCount = 1;
			tile.boundsMax[0] = tile.boundsMax[1] = 1200.0f;
			tile.boundsMax[2] = 100.0f;
		}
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
		return map;
	}

	/// MakeMap's map, loaded
	inline std::shared_ptr<gmx::level::Level> MakeLevel(bool ramp = false, gmx::level::VertexUse use = gmx::level::VertexUse::Drawn)
	{
		auto level = gmx::level::Level::Load("test", MakeMap(ramp), gmx::level::LightRange::None, use);
		EXPECT_TRUE(level.has_value()) << (level ? "" : level.error());
		return level ? *level : nullptr;
	}

	/// Adds a quad to tile 0 as a mesh of its own facing normal, and grows the tile's bounds to it. Charted, a luxel takes
	/// 16 units along u and v from the first corner, which is the quad's lowest along both
	inline void AddQuad(Level& level, const std::array<math::Vector3f, 4>& corners, const math::Vector3f& normal,
		const math::Vector3f& u = {}, const math::Vector3f& v = {}, int chartWidth = 0, int chartHeight = 0)
	{
		auto first = static_cast<std::uint32_t>(level.vertices.size());
		auto packed = gmxmap::PackNormal(normal.x, normal.y, normal.z);
		auto& tile = level.tiles[0];
		for (const auto& c : corners)
		{
			float du = (c.x - corners[0].x) * u.x + (c.y - corners[0].y) * u.y + (c.z - corners[0].z) * u.z;
			float dv = (c.x - corners[0].x) * v.x + (c.y - corners[0].y) * v.y + (c.z - corners[0].z) * v.z;
			level.vertices.push_back({{c.x, c.y, c.z}, packed, {du, dv}, {du / 16.0f + 0.5f, dv / 16.0f + 0.5f}, 0xffffffffu, 0u});
			const float point[3] = {c.x, c.y, c.z};
			for (int axis = 0; axis < 3; ++axis)
			{
				tile.boundsMin[axis] = std::min(tile.boundsMin[axis], point[axis]);
				tile.boundsMax[axis] = std::max(tile.boundsMax[axis], point[axis]);
			}
		}
		gmxmap::Mesh mesh{};
		mesh.vertexFirst = first;
		mesh.vertexCount = 4;
		mesh.indexFirst = static_cast<std::uint32_t>(level.indices.size());
		mesh.indexCount = 6;
		mesh.flags = gmxmap::MeshLightmapped;
		if (chartWidth && chartHeight)
		{
			mesh.chartWidth = static_cast<std::uint16_t>(chartWidth);
			mesh.chartHeight = static_cast<std::uint16_t>(chartHeight);
			mesh.luxelSize = 16.0f;
		}
		for (std::uint32_t i : {0u, 1u, 2u, 0u, 2u, 3u})
			level.indices.push_back(i);
		level.meshes.push_back(mesh);
		tile.meshCount = static_cast<std::uint32_t>(level.meshes.size());
	}
}
