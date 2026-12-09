#pragma once

// GMX maps: the on-disk layouts.
// A GMX map is a stock version 20 BSP holding a stub world and the map's entities, so a stock engine opens it. One
// entry in its game lump, id 'gmxd', is GMX's directory of 256 lumps, which hold the world.
// Little endian. World positions are doubles. Positions inside a tile are floats from the tile's corner (index times
// the tile size), inside a library model floats from the model's origin. Indices are u32, NoIndex for none

#include <cmath>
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
		/// The light vrad bakes, LDR and HDR as stock keeps both
		LightmapsLump = 20,
		LightmapsHdrLump = 21,
		InstanceLightLump = 22,
		InstanceLightHdrLump = 23,
		AmbientLump = 24,
		AmbientHdrLump = 25,
		WorldLightsLump = 26,
		WorldLightsHdrLump = 27,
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
	/// With LumpCompressed: the data cut into chunks, each its own LZMA stream, so they decompress apart. A ChunkedHeader,
	/// each chunk's length in the file as a uint64_t, then the chunks
	inline constexpr std::uint32_t LumpChunked = 1u << 1;
	/// With LumpChunked: each chunk is a Zstandard frame instead
	inline constexpr std::uint32_t LumpZstd = 1u << 2;

	struct ChunkedHeader
	{
		/// Decompressed, the last one's shorter
		std::uint64_t chunkLength;
		std::uint64_t chunkCount;
	};
	static_assert(sizeof(ChunkedHeader) == 16);

	/// How long the chunks Attach and Rewrite write are, decompressed
	inline constexpr std::uint64_t ChunkLength = 16ull << 20;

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
		/// LightingMode
		std::uint32_t lighting;
		/// WorldGeneration
		std::uint32_t worldGeneration;
		/// World units between the ground's luxels: a power of two that divides tileSize. 0 for DefaultGroundLuxelSize
		float groundLuxelSize;
		/// LightCompression
		std::uint32_t lightCompression;
		std::uint32_t reserved;
	};
	static_assert(sizeof(World) == 96);

	enum LightingMode : std::uint32_t
	{
		/// Light baked by vrad into the lighting lumps
		Lightmapped = 0,
	};

	enum WorldGeneration : std::uint32_t
	{
		/// vbsp's brushwork and gmx_map's keys, through gmxc
		VbspGeneration = 0,
	};

	enum LightCompression : std::uint32_t
	{
		/// The lighting lumps LZMA compressed, exact
		LzmaLight = 0,
	};

	inline constexpr double DefaultGroundLuxelSize = 32.0;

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
	/// Its vertices' colours are baked into its lightmap by vrad, and it's drawn with a white material: far LOD meshes, a
	/// material's average colour each
	inline constexpr std::uint32_t MeshColourInLight = 1u << 5;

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
	/// prop_static's disablevertexlighting: vrad bakes it no light, and it's lit from the ambient light where it stands
	inline constexpr std::uint32_t InstanceNoVertexLight = 1u << 3;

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

	/// LOD_NODES: the root first, over every tile, and each node's children together. A tile is a level 0 node, drawn
	/// with its own meshes. A node above is its children's meshes simplified, with lightmaps of their own, or has no meshes
	/// when that saves too little, and its children are drawn
	struct LodNode
	{
		/// 0 is one tile, n is 2^n tiles on a side
		std::uint32_t level;
		/// In 2^level tiles
		std::int32_t index[3];
		/// LOD_NODES. None for a tile's
		std::uint32_t firstChild, childCount;
		/// LOD_MESHES, from the node's corner. Their vertices and indices are in VERTICES and INDICES, after the tiles'
		std::uint32_t meshFirst, meshCount;
		/// LOD_ATLAS, or none
		std::uint32_t atlas;
		/// Past this from the eye, it's drawn instead of its children
		float switchDistance;
		/// The most its surface is from the full detail one
		float error;
		float reserved;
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

	/// Light as stock lightmaps hold it: r, g and b times 2^exponent, over 255
	struct ColorRGBExp32
	{
		std::uint8_t r, g, b;
		std::int8_t exponent;
	};
	static_assert(sizeof(ColorRGBExp32) == 4);

	/// A light style that isn't there
	inline constexpr std::uint8_t NoStyle = 255;

	/// LIGHTMAPS and LIGHTMAPS_HDR: this, then an entry per column (COLUMNS' order), then one per MESHES record and one per
	/// LOD_MESHES record after them, then the luxels. A column's lightmap is a luxel every groundLuxelSize units with one on each edge, rows south to north, each
	/// west to east, its edges the same luxels as its neighbours'. A mesh's is its chart
	struct LightmapsHeader
	{
		std::uint32_t columnCount;
		std::uint32_t meshCount;
	};
	static_assert(sizeof(LightmapsHeader) == 8);

	struct LightmapEntry
	{
		/// From the start of the lump, NoOffset for no light. Per style, a map, or four with LightmapBumped (the flat one,
		/// then the three bump directions as the engine orders them), each width * height luxels
		std::uint64_t dataOffset;
		std::uint16_t width, height;
		/// As a face's: up to four, the first 0 for the normal light, NoStyle past the last
		std::uint8_t styles[4];
		std::uint32_t flags;
		std::uint32_t reserved;
	};
	static_assert(sizeof(LightmapEntry) == 24);

	inline constexpr std::uint64_t NoOffset = ~0ull;

	/// LightmapEntry::flags
	inline constexpr std::uint32_t LightmapBumped = 1u << 0;

	/// INSTANCE_LIGHT and INSTANCE_LIGHT_HDR: an instance count, an entry per instance, then the colours. A studio model's
	/// vertices are its .vvd's, each body part's models' in order, which every LOD draws a share of. An embedded model's
	/// are its MODEL_MESHES' vertices, then its LODs'
	struct InstanceLightEntry
	{
		/// From the start of the lump, NoOffset for none
		std::uint64_t dataOffset;
		std::uint32_t vertexCount;
		std::uint32_t reserved;
	};
	static_assert(sizeof(InstanceLightEntry) == 16);

	/// AMBIENT and AMBIENT_HDR: a cell count, the cells sorted by z, then y, then x, then the samples. A cell is a tile's
	/// space, whether the map has a tile there or not. Models are lit from the samples around them, as from the engine's
	/// leaf ambient samples
	struct AmbientCell
	{
		/// Its corner is index times the tile size
		std::int32_t index[3];
		std::uint32_t sampleFirst, sampleCount;
	};
	static_assert(sizeof(AmbientCell) == 20);

	struct AmbientSample
	{
		/// From its cell's corner, in tileSize / 65536 steps
		std::uint16_t position[3];
		std::uint16_t reserved;
		/// Light arriving from +x, -x, +y, -y, +z and -z
		ColorRGBExp32 cube[6];
	};
	static_assert(sizeof(AmbientSample) == 32);

	/// vrad's ambient samples over the ground: a lattice GroundAmbientStep apart, the first half a step in from a column's
	/// corner, at each of these heights above the ground
	inline constexpr double GroundAmbientHeights[2] = {48.0, 256.0};

	/// 16 ground luxels, 512 units at least, made to divide the tile size
	inline double GroundAmbientStep(const World& world)
	{
		double luxel = world.groundLuxelSize > 0.0f ? world.groundLuxelSize : DefaultGroundLuxelSize;
		double spacing = 16.0 * luxel > 512.0 ? 16.0 * luxel : 512.0;
		double steps = std::floor(world.tileSize / spacing);
		return world.tileSize / (steps > 1.0 ? steps : 1.0);
	}

	/// WORLD_LIGHTS and WORLD_LIGHTS_HDR: the lights the engine lights models with, as stock dworldlight_t
	struct WorldLight
	{
		double origin[3];
		float intensity[3];
		/// The way a spot or the sun points
		float normal[3];
		/// emittype_t
		std::int32_t type;
		std::int32_t style;
		float stopdot, stopdot2, exponent, radius;
		float constantAttn, linearAttn, quadraticAttn;
		std::uint32_t flags;
	};
	static_assert(sizeof(WorldLight) == 88);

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
