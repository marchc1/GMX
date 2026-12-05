#pragma once

// GMX maps: the on-disk layouts.
// A GMX map is a stock version 20 BSP holding a stub world and the map's entities, so a stock engine opens it. One
// entry in its game lump, id 'gmxd', is GMX's directory of 256 lumps, which hold the world.
// Little endian. World positions are doubles. Positions inside a tile are floats from the tile's corner (index times
// the tile size), inside a library model floats from the model's origin. Indices are u32, NoIndex for none

#include <cstddef>
#include <cstdint>

namespace gmxmap
{
	inline constexpr std::uint32_t NoIndex = 0xFFFFFFFFu;

	inline constexpr std::int32_t StockIdent = 0x50534256;
	inline constexpr std::int32_t StockVersion = 20;
	inline constexpr int StockLumpCount = 64;
	inline constexpr int StockEntitiesLump = 0;
	inline constexpr int StockGameLump = 35;
	inline constexpr int StockPakfileLump = 40;

	/// The game lump entry's id, 'gmxd' as Source writes game lump ids
	inline constexpr std::int32_t DirectoryId = ('g' << 24) | ('m' << 16) | ('x' << 8) | 'd';
	inline constexpr std::uint16_t DirectoryGameLumpVersion = 1;
	/// The bytes G M X D
	inline constexpr std::uint32_t DirectoryMagic = 0x44584D47;
	inline constexpr std::uint32_t DirectoryVersion = 1;
	inline constexpr int LumpCount = 256;

	inline constexpr double DefaultTileSize = 8192.0;

	/// The entity marking a map as a GMX map. Its keys are the map's settings
	inline constexpr const char* MapEntity = "gmx_map";

	enum LumpId : int
	{
		WorldLump = 0,
		StringsLump = 1,
		TilesLump = 2,
		ColumnsLump = 3,
		VerticesLump = 4,
		IndicesLump = 5,
		MeshesLump = 6,
		ModelsLump = 7,
		ModelMeshesLump = 8,
		HullsLump = 9,
		HullDataLump = 10,
		PiecesLump = 11,
		InstancesLump = 12,
		SeasLump = 13,
		LodNodesLump = 14,
		LodMeshesLump = 15,
		LodAtlasLump = 16,
		PvsLump = 17,
		BrushModelsLump = 18,
		MaterialsLump = 19,
	};

	/// The stock lump_t of version 20
	struct StockLump
	{
		std::int32_t offset;
		std::int32_t length;
		std::int32_t version;
		std::int32_t fourCC;
	};
	static_assert(sizeof(StockLump) == 16);

	struct StockHeader
	{
		std::int32_t ident;
		std::int32_t version;
		StockLump lumps[StockLumpCount];
		std::int32_t mapRevision;
	};
	static_assert(sizeof(StockHeader) == 1036);

	/// dgamelump_t
	struct GameLumpEntry
	{
		std::int32_t id;
		std::uint16_t flags;
		std::uint16_t version;
		/// From the start of the file
		std::int32_t offset;
		std::int32_t length;
	};
	static_assert(sizeof(GameLumpEntry) == 16);

	struct DirectoryEntry
	{
		/// From the start of the file
		std::uint64_t offset;
		/// In the file
		std::uint64_t length;
		/// Decompressed
		std::uint64_t fullLength;
		std::uint32_t version;
		std::uint32_t flags;
	};
	static_assert(sizeof(DirectoryEntry) == 32);

	/// DirectoryEntry::flags
	inline constexpr std::uint32_t LumpCompressed = 1u << 0;

	struct Directory
	{
		std::uint32_t magic;
		std::uint32_t version;
		std::uint32_t lumpCount;
		std::uint32_t reserved;
		DirectoryEntry lumps[LumpCount];
	};
	static_assert(sizeof(Directory) == 16 + 32 * LumpCount);

	struct World
	{
		double tileSize;
		/// Units between heightfield samples: a power of two that divides tileSize
		double heightSpacing;
		/// Units a stored height step is
		double heightScale;
		/// The height a stored 0 is
		double heightOffset;
		/// The lowest and highest tile index on x, y and z that holds anything
		std::int32_t tileMin[3];
		std::int32_t tileMax[3];
		std::uint32_t tileCount;
		/// Samples on a column's side: tileSize / heightSpacing + 1, the edge shared with the next column
		std::uint32_t samplesPerColumn;
		std::uint32_t columnCount;
		std::uint32_t seaCount;
		/// World units per texel of the ground's material
		float groundTexelSize;
		std::uint32_t reserved[5];
	};
	static_assert(sizeof(World) == 96);

	/// TILES, sorted by z, then y, then x
	struct Tile
	{
		/// Its corner is index times the tile size
		std::int32_t index[3];
		std::uint32_t flags;
		std::uint32_t meshFirst, meshCount;
		std::uint32_t instanceFirst, instanceCount;
		std::uint32_t pieceFirst, pieceCount;
		/// The LOD tree's leaf for it
		std::uint32_t lodNode;
		/// What it holds, from its corner. Can stick out past the tile
		float boundsMin[3];
		float boundsMax[3];
		std::uint32_t reserved[3];
	};
	static_assert(sizeof(Tile) == 80);

	/// Tile::flags
	inline constexpr std::uint32_t TileSolid = 1u << 0;

	/// COLUMNS: the records, then their data
	struct Column
	{
		/// x and y, those of the tiles above it
		std::int32_t index[2];
		/// MATERIALS: a Lightmapped_4WayBlend material, or any other with one texture
		std::uint32_t material;
		/// In stored steps
		std::int16_t heightMin, heightMax;
		/// From the start of the lump: i16 heights[n * n], u8 blend[n * n][3], u8 holes[(n * n + 7) / 8], n being
		/// samplesPerColumn. Rows south to north, each west to east. A hole bit is the cell from its sample up and east
		std::uint64_t dataOffset;
		std::uint32_t reserved[2];
	};
	static_assert(sizeof(Column) == 32);

	struct Vertex
	{
		float position[3];
		/// 10 bits each for x, y and z, -1 to 1 (PackNormal)
		std::uint32_t normal;
		/// In texels: divided by the material's size when drawn
		float uv[2];
		/// Its place in its mesh's lightmap chart, in luxels: luxel k's centre is at k + 0.5
		float luxel[2];
		/// 0xAARRGGBB
		std::uint32_t colour;
		/// 0xAARRGGBB: a four-way blend material's weights, as the engine's vertex specular
		std::uint32_t blend;
	};
	static_assert(sizeof(Vertex) == 40);

	/// MESHES, MODEL_MESHES and LOD_MESHES. Triangles are wound clockwise seen from the front, as Source's are
	struct Mesh
	{
		/// MATERIALS
		std::uint32_t material;
		std::uint32_t vertexFirst, vertexCount;
		/// Triangle lists, relative to vertexFirst
		std::uint32_t indexFirst, indexCount;
		/// Its lightmap chart's size in luxels, 0 for none. Its faces' lightmaps sit apart in it, a luxel between them
		std::uint16_t chartWidth, chartHeight;
		/// World units per luxel, its finest face's
		float luxelSize;
		std::uint32_t flags;
	};
	static_assert(sizeof(Mesh) == 32);

	/// Mesh::flags
	inline constexpr std::uint32_t MeshLightmapped = 1u << 0;
	inline constexpr std::uint32_t MeshFourWayBlend = 1u << 1;
	inline constexpr std::uint32_t MeshTranslucent = 1u << 2;
	inline constexpr std::uint32_t MeshNoShadow = 1u << 3;
	/// Collides as a triangle soup: ground that isn't heightfield, roads
	inline constexpr std::uint32_t MeshCollides = 1u << 4;

	enum ModelKind : std::uint32_t
	{
		/// A game .mdl, drawn and collided as the engine does it
		StudioModel = 0,
		/// Meshes and hulls in the file
		EmbeddedModel = 1,
	};

	struct Model
	{
		std::uint32_t kind;
		/// STRINGS: the .mdl's path, or a name
		std::uint32_t name;
		/// MODEL_MESHES
		std::uint32_t meshFirst, meshCount;
		/// HULLS
		std::uint32_t hullFirst, hullCount;
		float boundsMin[3];
		float boundsMax[3];
		/// MODEL_MESHES: simpler versions of itself
		std::uint32_t lodFirst, lodCount;
		std::uint32_t reserved[2];
	};
	static_assert(sizeof(Model) == 64);

	struct Hull
	{
		/// HULL_DATA's vertices and planes
		std::uint32_t vertexFirst, vertexCount;
		std::uint32_t planeFirst, planeCount;
		/// CONTENTS_ flags
		std::uint32_t contents;
		/// MATERIALS: what it's made of, for physics
		std::uint32_t material;
	};
	static_assert(sizeof(Hull) == 24);

	/// A hull's side, pointing out: normal . p = distance on it. Includes the bevels a box needs to slide along it
	struct HullPlane
	{
		float normal[3];
		float distance;
		/// MATERIALS
		std::uint32_t material;
	};
	static_assert(sizeof(HullPlane) == 20);

	/// HULL_DATA: u32 vertexCount, float vertices[vertexCount][3], u32 planeCount, HullPlane planes[planeCount]
	struct HullVertex
	{
		float position[3];
	};
	static_assert(sizeof(HullVertex) == 12);

	/// A convex piece of the world: a brush
	struct Piece
	{
		/// HULLS, from its tile's corner
		std::uint32_t hull;
		/// MESHES: its own drawn faces, or none when they're in the tile's meshes
		std::uint32_t faceMesh;
	};
	static_assert(sizeof(Piece) == 8);

	struct Instance
	{
		double origin[3];
		/// x, y, z, w
		float rotation[4];
		float scale;
		/// MODELS
		std::uint32_t model;
		std::uint32_t skin;
		std::uint32_t flags;
		/// 0 for none
		float fadeMin, fadeMax;
	};
	static_assert(sizeof(Instance) == 64);

	/// Instance::flags
	inline constexpr std::uint32_t InstanceSolid = 1u << 0;
	inline constexpr std::uint32_t InstanceCastsShadows = 1u << 1;
	inline constexpr std::uint32_t InstanceNoLodMerge = 1u << 2;

	/// A sea: water from bottom to surface over a rectangle, where nothing solid is
	struct Sea
	{
		double surface;
		double bottom;
		double areaMin[2];
		double areaMax[2];
		/// MATERIALS
		std::uint32_t surfaceMaterial;
		std::uint32_t undersideMaterial;
		/// CONTENTS_WATER or CONTENTS_SLIME
		std::uint32_t contents;
		std::uint32_t reserved;
	};
	static_assert(sizeof(Sea) == 64);

	struct LodNode
	{
		/// 0 is one tile, n is 2^n tiles on a side
		std::uint32_t level;
		/// In 2^level tiles
		std::int32_t index[3];
		std::uint32_t firstChild, childCount;
		/// LOD_MESHES, from the node's corner
		std::uint32_t meshFirst, meshCount;
		/// LOD_ATLAS, or none
		std::uint32_t atlas;
		/// Past this from the eye, it's drawn instead of its children
		float switchDistance;
		float reserved[2];
	};
	static_assert(sizeof(LodNode) == 48);

	/// What a material is made of and how it draws
	struct Material
	{
		/// STRINGS
		std::uint32_t name;
		/// STRINGS: its $surfaceprop, or none for "default"
		std::uint32_t surfaceProp;
		std::uint32_t flags;
		/// Its texture's average colour, linear
		float reflectivity[3];
		/// SURF_ flags, as a trace's surface gives them
		std::uint32_t surfaceFlags;
		std::uint32_t reserved;
	};
	static_assert(sizeof(Material) == 32);

	/// Material::flags
	inline constexpr std::uint32_t MaterialTranslucent = 1u << 0;
	inline constexpr std::uint32_t MaterialFourWayBlend = 1u << 1;
	inline constexpr std::uint32_t MaterialWater = 1u << 2;
	inline constexpr std::uint32_t MaterialNoDraw = 1u << 3;
	inline constexpr std::uint32_t MaterialBumped = 1u << 4;

	// CONTENTS_ flags
	inline constexpr std::uint32_t ContentsSolid = 0x1;
	inline constexpr std::uint32_t ContentsWindow = 0x2;
	inline constexpr std::uint32_t ContentsGrate = 0x8;
	inline constexpr std::uint32_t ContentsSlime = 0x10;
	inline constexpr std::uint32_t ContentsWater = 0x20;
	inline constexpr std::uint32_t ContentsMoveable = 0x4000;
	inline constexpr std::uint32_t ContentsPlayerClip = 0x10000;
	inline constexpr std::uint32_t ContentsMonsterClip = 0x20000;
	inline constexpr std::uint32_t ContentsDetail = 0x8000000;
	inline constexpr std::uint32_t ContentsLadder = 0x20000000;

	/// A unit normal as Vertex::normal holds it
	inline std::uint32_t PackNormal(float x, float y, float z)
	{
		auto field = [](float v) {
			if (v < -1.0f)
				v = -1.0f;
			if (v > 1.0f)
				v = 1.0f;
			return static_cast<std::uint32_t>(static_cast<int>((v * 0.5f + 0.5f) * 1023.0f + 0.5f)) & 0x3FFu;
		};
		return field(x) | (field(y) << 10) | (field(z) << 20);
	}

	inline void UnpackNormal(std::uint32_t packed, float& x, float& y, float& z)
	{
		auto value = [](std::uint32_t bits) { return static_cast<float>(bits & 0x3FFu) / 1023.0f * 2.0f - 1.0f; };
		x = value(packed);
		y = value(packed >> 10);
		z = value(packed >> 20);
	}
}
