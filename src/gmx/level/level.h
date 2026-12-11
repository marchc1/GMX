#pragma once

#include "gmx/math/vector.h"
#include "gmx/partition/spatial_grid.h"

#include "gmxmaplib.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// A GMX map (gmxmap.h) loaded whole: its lumps as records, and lookups over its tiles and heightfield columns.
// The heightfield's cells are split from their south west corner to their north east one: a cell is the triangle on
// the east side of that diagonal and the one on the north side

namespace gmx::level
{
	struct Column
	{
		gmxmap::Column record;
		std::vector<std::int16_t> heights;
		/// Three a sample: the weights of a four-way blend material's second, third and fourth textures
		std::vector<std::uint8_t> blend;
		/// A bit a sample: the cell from that sample up and east has no ground
		std::vector<std::uint8_t> holes;
	};

	/// Which of a map's two lights a load reads: none, or vrad's LDR or HDR one
	enum class LightRange
	{
		None,
		Ldr,
		Hdr,
	};

	/// What decides the light range when a map loads: the client's renderer, by its HDR mode. Without one, none
	void SetLightRangeSource(LightRange (*source)());
	LightRange CurrentLightRange();

	/// The lighting lumps a load in that range leaves unread
	std::array<bool, gmxmap::LumpCount> UnreadLightLumps(LightRange range);

	/// What a load keeps of the map's vertices: all of them for drawing, or their shapes alone (a dedicated server)
	enum class VertexUse
	{
		Drawn,
		Shape,
	};

	/// A vertex as collision and traces take it: from its tile's corner, and its normal (gmxmap::PackNormal)
	struct ShapeVertex
	{
		float position[3];
		std::uint32_t normal;
	};

	/// The light vrad baked into a map, in one range
	struct Light
	{
		LightRange range = LightRange::None;
		/// The columns', and the meshes' until the renderer takes them (TakeMeshLightmaps)
		mutable gmxmap::Lightmaps lightmaps;
		gmxmap::InstanceLight instances;
		gmxmap::Ambient ambient;
		std::vector<gmxmap::WorldLight> worldLights;
		/// LIGHTMAPS as the map stores it, for the meshes' lightmaps again once they're taken. Without its data it's read
		/// again by reread, from where entry says
		gmxmap::StoredLump stored;
		std::function<bool(gmxmap::StoredLump& stored)> reread;
		/// Whether the map has any: lightmaps for its columns and meshes
		bool baked = false;

		bool Baked() const { return baked; }

		/// The meshes' lightmaps, out of lightmaps the first time and from stored after, read again by reread when it has no
		/// data. Empty when stored doesn't read. Main thread
		std::vector<gmxmap::Lightmap> TakeMeshLightmaps() const;
	};

	struct Level
	{
		/// range: the light it reads. Each of map's lumps is let go of once it's read
		static std::expected<std::shared_ptr<Level>, std::string> Load(std::string name, gmxmap::Map map,
			LightRange range = LightRange::None, VertexUse use = VertexUse::Drawn);

		std::string name;
		/// The stub's entity lump
		std::string entities;
		gmxmap::World world{};
		std::vector<std::string> strings;
		std::vector<gmxmap::Material> materials;
		std::vector<gmxmap::Tile> tiles;
		std::vector<Column> columns;
		/// VERTICES whole, or empty when only their shapes were kept
		std::vector<gmxmap::Vertex> vertices;
		std::vector<ShapeVertex> shapeVertices;
		std::vector<std::uint32_t> indices;
		std::vector<gmxmap::Mesh> meshes;
		std::vector<gmxmap::Model> models;
		std::vector<gmxmap::Mesh> modelMeshes;
		std::vector<gmxmap::Hull> hulls;
		gmxmap::HullData hullData;
		std::vector<gmxmap::Piece> pieces;
		std::vector<gmxmap::Instance> instances;
		std::vector<gmxmap::Sea> seas;
		/// The LOD tree, the root first (gmxmap::LodNode), and its nodes' meshes. Empty for a map without one
		std::vector<gmxmap::LodNode> lodNodes;
		std::vector<gmxmap::Mesh> lodMeshes;
		Light light;
		/// Each hull's bounds, in its own coordinates
		std::vector<partition::Bounds> hullBounds;
		/// By MESHES record, its vertices' bounds in its tile
		std::vector<partition::Bounds> meshBounds;
		/// What its tiles and its ground's columns from their lowest height up reach, in the world. Min past max for none.
		/// Seas aren't in it: a map's sea can reach far past its land
		partition::Bounds extent{{1e300, 1e300, 1e300}, {-1e300, -1e300, -1e300}};

		/// A vertex's shape, whichever were kept
		ShapeVertex Shape(std::size_t vertex) const
		{
			if (vertex < shapeVertices.size())
				return shapeVertices[vertex];
			const auto& whole = vertices[vertex];
			return {{whole.position[0], whole.position[1], whole.position[2]}, whole.normal};
		}
		std::size_t VertexCount() const { return vertices.empty() ? shapeVertices.size() : vertices.size(); }

		double TileSize() const { return world.tileSize; }
		math::Vector3d Corner(const gmxmap::Tile& tile) const;
		/// What it holds, in the world
		partition::Bounds BoundsOf(const gmxmap::Tile& tile) const;
		const gmxmap::Tile* TileAt(std::int32_t x, std::int32_t y, std::int32_t z) const;

		/// The tiles whose content may reach into the box
		template <class Fn>
		void ForEachTileTouching(const partition::Bounds& box, Fn&& fn) const
		{
			if (tiles.empty())
				return;
			std::int32_t low[3], high[3];
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				low[axis] = std::max(TileIndexOf(box.min[axis]) - overhang_, world.tileMin[axis]);
				high[axis] = std::min(TileIndexOf(box.max[axis]) + overhang_, world.tileMax[axis]);
				if (low[axis] > high[axis])
					return;
			}
			// past this many cells, walking the tiles is quicker than looking up cells
			auto cells = static_cast<double>(high[0] - low[0] + 1) * (high[1] - low[1] + 1) * (high[2] - low[2] + 1);
			if (cells > static_cast<double>(tiles.size()))
			{
				for (const auto& tile : tiles)
				{
					if (partition::Overlaps(BoundsOf(tile), box))
						fn(tile);
				}
				return;
			}
			for (auto z = low[2]; z <= high[2]; ++z)
				for (auto y = low[1]; y <= high[1]; ++y)
					for (auto x = low[0]; x <= high[0]; ++x)
					{
						const auto* tile = TileAt(x, y, z);
						if (tile && partition::Overlaps(BoundsOf(*tile), box))
							fn(*tile);
					}
		}

		std::int32_t TileIndexOf(double coordinate) const;

		const Column* ColumnAt(std::int32_t x, std::int32_t y) const;
		/// The heightfield's height at a sample, in the world
		double SampleHeight(const Column& column, std::uint32_t i, std::uint32_t j) const;
		math::Vector3d SamplePoint(const Column& column, std::uint32_t i, std::uint32_t j) const;
		bool IsHole(const Column& column, std::uint32_t i, std::uint32_t j) const;
		/// Nullopt off the heightfield and in its holes
		std::optional<double> GroundHeight(double x, double y) const;

		/// Its name, or "" for none
		const std::string& MaterialName(std::uint32_t material) const;

		/// What a trace's csurface_t gives for a material
		struct SurfaceInfo
		{
			const char* name = "";
			std::int16_t props = 0;
			std::uint16_t flags = 0;
		};
		SurfaceInfo Surface(std::uint32_t material) const;

		/// Each material's surface data index from its $surfaceprop, by indexOf. Unknown ones are 0, "default"
		void ResolveSurfaces(const std::function<int(const char* name)>& indexOf);
		std::vector<std::int16_t> surfaceIndices;
		const std::string& String(std::uint32_t index) const;

		/// What the map uses in memory
		std::size_t Bytes() const;
		std::vector<std::pair<const char*, std::size_t>> BytesByPart() const;

		/// Light arriving from +x, -x, +y, -y, +z and -z, linear
		using Cube = std::array<math::Vector3f, 6>;

		/// The baked ambient light at a point, as the engine takes a leaf's ambient samples: those near it, and the ground
		/// lattice's around it (gmxmap::GroundAmbientStep), weighed by the inverse square of their distance. Nullopt with
		/// none near
		std::optional<Cube> AmbientAt(const math::Vector3d& point) const;

	private:
		struct Key
		{
			std::int32_t x = 0, y = 0, z = 0;
			bool operator==(const Key&) const = default;
		};
		struct KeyHash
		{
			std::size_t operator()(const Key& key) const
			{
				auto mix = static_cast<std::uint64_t>(static_cast<std::uint32_t>(key.x)) * 0x9E3779B97F4A7C15ull;
				mix ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(key.y)) * 0xC2B2AE3D27D4EB4Full;
				mix ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(key.z)) * 0x165667B19E3779F9ull;
				return static_cast<std::size_t>(mix ^ (mix >> 29));
			}
		};

		std::unordered_map<Key, std::uint32_t, KeyHash> tileIndex_;
		std::unordered_map<Key, std::uint32_t, KeyHash> columnIndex_;
		/// World units an ambient lookup's grid cells are across: a lookup sees the samples in the 27 around its point
		static constexpr double AmbientGrid = 512.0;
		static Key AmbientKey(const math::Vector3d& point);

		/// The ambient samples' positions in the world, the samples with each AmbientGrid cell's together, and by cell, where
		/// its are in that
		std::vector<math::Vector3d> ambientPositions_;
		std::vector<std::uint32_t> ambientByCell_;
		std::unordered_map<Key, std::pair<std::uint32_t, std::uint32_t>, KeyHash> ambientIndex_;
		/// How many tiles past its own a tile's content can reach
		std::int32_t overhang_ = 0;
	};

	/// Pitch, yaw and roll in degrees of an instance's rotation, as QuaternionAngles gives them
	math::Vector3f InstanceAngles(const gmxmap::Instance& instance);

	/// How far from its origin an instance reaches, however it's turned
	double InstanceRadius(const Level& level, const gmxmap::Instance& instance);

	/// Whether a column is all under a sea, deeper than depth
	bool Submerged(const Level& level, const Column& column, double depth);

	/// The GMX map loaded now, or null
	std::shared_ptr<const Level> CurrentLevel();
	void SetCurrentLevel(std::shared_ptr<const Level> level);
}
