#pragma once

// GMX BSP, revision 1: the on-disk layouts.
// A stock dheader_t with version GMX\0, then GMX's header and lump table. Changed lumps keep their stock slot with
// version GmxLumpVersion, even when empty; unchanged ones stay stock. Padding is explicit: every double sits on 8
// bytes, and inside variable lumps every count is followed by padding so the records after it start on 8 bytes

#include <cstddef>
#include <cstdint>

namespace gmxbsp
{
	inline constexpr std::int32_t Ident = 0x50534256;
	inline constexpr std::int32_t Version = 0x00584D47;
	inline constexpr std::int32_t Revision = 1;

	/// lump_t::version of a changed stock lump
	inline constexpr std::int32_t GmxLumpVersion = 0x101;
	/// Game lumps: 0x100 + the stock version they widen
	inline constexpr std::uint16_t StaticPropsVersion = 0x10A;
	inline constexpr std::uint16_t DetailPropsVersion = 0x104;

	inline constexpr int StockLumps = 64;
	inline constexpr int GmxLumps = 64;
	inline constexpr int ReservedBytes = 256;

	/// GMX lump ids
	enum GmxLumpId : int
	{
		LightingLayersLump = 0,
		/// GMX world entities (gmx_world, ...), as entity lump text
		WorldLump = 1,
		/// The map's brushwork: a whole GMX BSP, loaded as a BSP-insert at the origin
		BrushworkLump = 2,
		/// Triangles beside the brushes, wound clockwise from the front: int32 vertex, triangle and material counts and
		/// a zero, then the vertices (double x, y, z, then s and t in texels, then uint8 weights of a four-way blend
		/// material's four textures), the triangles (uint32 a, b, c, material), and the material names, each ending in a
		/// zero byte
		MeshesLump = 3,
	};

	struct StockLump
	{
		std::int32_t offset;
		std::int32_t length;
		std::int32_t version;
		std::int32_t fourCC;
	};

	struct GmxLump
	{
		std::int64_t offset;
		std::int64_t length;
		std::int32_t version;
		/// uncompressed length when LZMA compressed, as stock
		std::int32_t fourCC;
		/// the stock lump this stands in for, -1 for none. Length 0 means unused, and then this is -1
		std::int32_t replaces;
		std::int32_t reserved;
	};

	/// The whole header, from the start of the file
	struct Header
	{
		std::int32_t ident;
		std::int32_t version;
		StockLump lumps[StockLumps];
		std::int32_t mapRevision;

		std::int32_t gmxVersion;
		/// from gmxVersion to the end of reserved
		std::int32_t gmxHeaderSize;
		std::int32_t flags;
		/// inside it the world is the BSP's, outside it's open
		double coreMins[3];
		double coreMaxs[3];
		GmxLump gmxLumps[GmxLumps];
		std::uint8_t reserved[ReservedBytes];
	};

	inline constexpr std::int32_t GmxHeaderSize = static_cast<std::int32_t>(sizeof(Header) - offsetof(Header, gmxVersion));

	static_assert(sizeof(StockLump) == 16);
	static_assert(sizeof(GmxLump) == 32);
	static_assert(offsetof(Header, mapRevision) == 0x408);
	static_assert(offsetof(Header, gmxVersion) == 0x40C);
	static_assert(offsetof(Header, coreMins) == 0x418);
	static_assert(offsetof(Header, coreMaxs) == 0x430);
	static_assert(offsetof(Header, gmxLumps) == 0x448);
	static_assert(offsetof(Header, reserved) == 0xC48);
	static_assert(sizeof(Header) == 0xD48);
	static_assert(GmxHeaderSize == 2364);

	// Stock lump numbers revision 1 changes
	enum StockLumpId : int
	{
		PlanesLump = 1,
		VertexesLump = 3,
		NodesLump = 5,
		TexInfoLump = 6,
		FacesLump = 7,
		OcclusionLump = 9,
		LeafsLump = 10,
		EdgesLump = 12,
		ModelsLump = 14,
		WorldLightsLump = 15,
		LeafFacesLump = 16,
		LeafBrushesLump = 17,
		BrushSidesLump = 19,
		AreaPortalsLump = 21,
		DispInfoLump = 26,
		VertNormalIndicesLump = 31,
		LeafAmbientIndexHdrLump = 51,
		LeafAmbientIndexLump = 52,
		OriginalFacesLump = 27,
		PhysCollideLump = 29,
		GameLump = 35,
		LeafWaterDataLump = 36,
		PrimitivesLump = 37,
		PrimVertsLump = 38,
		PrimIndicesLump = 39,
		ClipPortalVertsLump = 41,
		CubemapsLump = 42,
		OverlaysLump = 45,
		LeafMinDistToWaterLump = 46,
		WaterOverlaysLump = 50,
		LeafAmbientLightingHdrLump = 55,
		LeafAmbientLightingLump = 56,
		WorldLightsHdrLump = 54,
		FacesHdrLump = 58,
	};

	struct Plane
	{
		double normal[3];
		double dist;
		std::int32_t type;
		std::int32_t pad;
	};
	static_assert(sizeof(Plane) == 40);

	struct Vertex
	{
		double point[3];
	};
	static_assert(sizeof(Vertex) == 24);

	struct Node
	{
		std::int32_t planenum;
		std::int32_t children[2];
		std::int32_t pad;
		double mins[3];
		double maxs[3];
		std::int32_t firstface;
		std::int32_t numfaces;
		std::int32_t area;
		std::int32_t pad2;
	};
	static_assert(offsetof(Node, mins) == 16);
	static_assert(sizeof(Node) == 80);

	struct TexInfo
	{
		double textureVecs[2][4];
		double lightmapVecs[2][4];
		std::int32_t flags;
		std::int32_t texdata;
	};
	static_assert(sizeof(TexInfo) == 136);

	/// Face::lightingLayers
	enum LightingLayer : std::int32_t
	{
		LightmapLayer = 1 << 0,
		SunVisibilityLayer = 1 << 1,
		SkyVisibilityLayer = 1 << 2,
	};

	struct Face
	{
		std::int32_t planenum;
		std::uint8_t side;
		std::uint8_t onNode;
		std::uint8_t pad[2];
		std::int32_t firstedge;
		std::int32_t numedges;
		std::int32_t texinfo;
		std::int32_t dispinfo;
		std::int32_t surfaceFogVolumeID;
		std::uint8_t styles[4];
		std::int32_t lightofs;
		std::int32_t pad2;
		double area;
		/// in luxels: grows with the world
		std::int64_t lightmapMins[2];
		std::int32_t lightmapSize[2];
		std::int32_t origFace;
		/// top bit: no dynamic shadows
		std::uint32_t numPrims;
		std::uint32_t firstPrimID;
		std::uint32_t smoothingGroups;
		std::int32_t lightingLayers;
		std::int32_t pad3;
	};
	static_assert(offsetof(Face, area) == 40);
	static_assert(offsetof(Face, lightmapMins) == 48);
	static_assert(offsetof(Face, lightingLayers) == 88);
	static_assert(sizeof(Face) == 96);

	struct Leaf
	{
		std::int32_t contents;
		std::int32_t cluster;
		std::int16_t area;
		std::int16_t flags;
		std::int32_t pad;
		double mins[3];
		double maxs[3];
		std::uint32_t firstleafface;
		std::uint32_t numleaffaces;
		std::uint32_t firstleafbrush;
		std::uint32_t numleafbrushes;
		std::int32_t leafWaterDataID;
		std::int32_t pad2;
	};
	static_assert(offsetof(Leaf, mins) == 16);
	static_assert(sizeof(Leaf) == 88);

	struct Edge
	{
		std::int32_t v[2];
	};
	static_assert(sizeof(Edge) == 8);

	struct Model
	{
		double mins[3];
		double maxs[3];
		double origin[3];
		std::int32_t headnode;
		std::int32_t firstface;
		std::int32_t numfaces;
		std::int32_t pad;
	};
	static_assert(sizeof(Model) == 88);

	/// Light modes: the gmx_lightmode keyvalue on lights, and WorldLight::lightMode
	enum LightMode : std::int32_t
	{
		BakedLight = 0,
		MixedLight = 1,
		RuntimeLight = 2,
	};

	/// GMod's world light version 1 (100 bytes stock), origin in double
	struct WorldLight
	{
		double origin[3];
		float intensity[3];
		float normal[3];
		float shadowCastOffset[3];
		std::int32_t cluster;
		std::int32_t type;
		std::int32_t style;
		float stopdot;
		float stopdot2;
		float exponent;
		float radius;
		float constantAttn;
		float linearAttn;
		float quadraticAttn;
		std::int32_t flags;
		std::int32_t texinfo;
		std::int32_t owner;
		std::int32_t lightMode;
		std::int32_t pad;
	};
	static_assert(offsetof(WorldLight, cluster) == 60);
	static_assert(sizeof(WorldLight) == 120);

	using LeafFace = std::uint32_t;
	using LeafBrush = std::uint32_t;

	struct BrushSide
	{
		std::int32_t planenum;
		std::int32_t texinfo;
		std::int32_t dispinfo;
		std::int16_t bevel;
		std::int16_t thin;
	};
	static_assert(sizeof(BrushSide) == 16);

	struct AreaPortal
	{
		std::int32_t portalKey;
		std::int32_t otherArea;
		std::int32_t firstClipPortalVert;
		std::int32_t numClipPortalVerts;
		std::int32_t planenum;
	};
	static_assert(sizeof(AreaPortal) == 20);

	using ClipPortalVert = Vertex;

	struct DispSubNeighbor
	{
		/// -1 for none
		std::int32_t neighbor;
		std::uint8_t neighborOrientation;
		std::uint8_t span;
		std::uint8_t neighborSpan;
		std::uint8_t pad;
	};

	struct DispNeighbor
	{
		DispSubNeighbor subNeighbors[2];
	};

	struct DispCornerNeighbors
	{
		std::int32_t neighbors[4];
		std::int32_t count;
	};

	inline constexpr int AllowedVertsWords = 10;

	struct DispInfo
	{
		double startPosition[3];
		std::int32_t dispVertStart;
		std::int32_t dispTriStart;
		std::int32_t power;
		std::int32_t minTess;
		float smoothingAngle;
		std::int32_t contents;
		std::int32_t mapFace;
		std::int32_t lightmapAlphaStart;
		std::int32_t lightmapSamplePositionStart;
		std::int32_t pad;
		DispNeighbor edgeNeighbors[4];
		DispCornerNeighbors cornerNeighbors[4];
		std::uint32_t allowedVerts[AllowedVertsWords];
	};
	static_assert(sizeof(DispSubNeighbor) == 8);
	static_assert(sizeof(DispNeighbor) == 16);
	static_assert(sizeof(DispCornerNeighbors) == 20);
	static_assert(offsetof(DispInfo, edgeNeighbors) == 64);
	static_assert(sizeof(DispInfo) == 248);

	struct LeafWaterData
	{
		double surfaceZ;
		double minZ;
		std::int32_t surfaceTexInfoID;
		std::int32_t pad;
	};
	static_assert(sizeof(LeafWaterData) == 24);

	struct Primitive
	{
		std::uint8_t type;
		std::uint8_t pad[3];
		std::uint32_t firstIndex;
		std::uint32_t indexCount;
		std::uint32_t firstVert;
		std::uint32_t vertCount;
	};
	static_assert(sizeof(Primitive) == 20);

	using PrimVert = Vertex;
	using PrimIndex = std::uint32_t;

	struct Cubemap
	{
		double origin[3];
		std::int32_t size;
		std::int32_t pad;
	};
	static_assert(sizeof(Cubemap) == 32);

	template <int FaceCount>
	struct OverlayOf
	{
		std::int32_t id;
		std::int32_t texInfo;
		/// face count in the low 14 bits, render order above
		std::uint32_t faceCountAndRenderOrder;
		std::int32_t faces[FaceCount];
		float u[2];
		float v[2];
		/// relative to origin
		float uvPoints[4][3];
		std::int32_t pad;
		double origin[3];
		float basisNormal[3];
		std::int32_t pad2;
	};
	using Overlay = OverlayOf<64>;
	using WaterOverlay = OverlayOf<256>;
	static_assert(offsetof(Overlay, origin) == 336);
	static_assert(sizeof(Overlay) == 376);
	static_assert(offsetof(WaterOverlay, origin) == 1104);
	static_assert(sizeof(WaterOverlay) == 1144);

	using LeafMinDistToWater = float;

	/// Leaf ambient index (51, 52), one per leaf. The engine fills firstAmbientSample itself as a running sum of the
	/// counts, so samples go in leaf order. Readers ignore it; GMX's tools write the running sum, the converter keeps
	/// what stock wrote
	struct LeafAmbientIndex
	{
		std::uint32_t ambientSampleCount;
		std::uint32_t firstAmbientSample;
	};
	static_assert(sizeof(LeafAmbientIndex) == 8);

	/// Vertex normal indices (31)
	using VertNormalIndex = std::uint32_t;

	/// The stock 24-byte CompressedLightCube, then the sample's position
	struct LeafAmbientLighting
	{
		std::uint8_t cube[24];
		double position[3];
	};
	static_assert(sizeof(LeafAmbientLighting) == 48);

	/// Occlusion lump: int32 count, int32 pad, Occluder[count], int32 polyCount, stock doccluderpolydata_t[polyCount],
	/// int32 indexCount, int32 indices[indexCount] (into the vertexes lump)
	struct Occluder
	{
		std::int32_t flags;
		std::int32_t firstPoly;
		std::int32_t polyCount;
		std::int32_t area;
		double mins[3];
		double maxs[3];
	};
	static_assert(sizeof(Occluder) == 64);

	/// The game lump (35) at GmxLumpVersion: int32 count, int32 pad, then these. Offsets are from the start of lump 35,
	/// so it can sit anywhere in the file
	struct GameLumpEntry
	{
		std::int32_t id;
		std::uint16_t flags;
		std::uint16_t version;
		std::int64_t offset;
		/// uncompressed, as stock, when the game lump is LZMA compressed
		std::int64_t length;
	};
	static_assert(sizeof(GameLumpEntry) == 24);

	/// Game lump 'sprp' at StaticPropsVersion: int32 dictionary count, then 128-byte names as stock, int32 leaf count,
	/// uint32 leaves, int32 prop count, padding to 8, then these. GMod's v10 with doubles, wide indices, and v7's colour
	/// and v11's scale
	struct StaticProp
	{
		double origin[3];
		float angles[3];
		std::uint32_t propType;
		std::uint32_t firstLeaf;
		std::uint32_t leafCount;
		std::uint8_t solid;
		std::uint8_t pad[3];
		std::int32_t skin;
		float fadeMinDist;
		float fadeMaxDist;
		double lightingOrigin[3];
		float forcedFadeScale;
		std::uint16_t minDXLevel;
		std::uint16_t maxDXLevel;
		/// GMod's engine reads only the low byte
		std::uint32_t flags;
		std::uint16_t lightmapResolutionX;
		std::uint16_t lightmapResolutionY;
		/// RGBA, as GMod's v7+ (255 255 255 255 when unset)
		std::uint8_t diffuseModulation[4];
		/// as GMod's v11+ (1 when unset)
		float uniformScale;
	};
	static_assert(offsetof(StaticProp, lightingOrigin) == 64);
	static_assert(offsetof(StaticProp, diffuseModulation) == 104);
	static_assert(sizeof(StaticProp) == 112);

	/// Game lump 'dprp' at DetailPropsVersion: the dictionaries as stock, then int32 count, padding to 8, then these
	struct DetailProp
	{
		double origin[3];
		float angles[3];
		std::uint32_t detailModel;
		std::uint32_t leaf;
		std::uint8_t lighting[4];
		std::uint32_t lightStyles;
		std::uint8_t lightStyleCount;
		std::uint8_t swayAmount;
		std::uint8_t shapeAngle;
		std::uint8_t shapeSize;
		std::uint8_t orientation;
		std::uint8_t pad2[3];
		std::uint8_t type;
		std::uint8_t pad3[3];
		float scale;
		std::int32_t pad4;
	};
	static_assert(offsetof(DetailProp, leaf) == 40);
	static_assert(sizeof(DetailProp) == 72);

	/// PhysCollide at GmxLumpVersion: per model a ModelCollide, then per piece a CollidePiece and its data (the stock
	/// solids then key data, relative to the piece's origin), padded to 8. {-1, 0} ends the lump.
	/// PhysDisp (28) stays stock and optional: the engine builds displacement collision without it
	struct ModelCollide
	{
		std::int32_t modelIndex;
		std::int32_t pieceCount;
	};

	struct CollidePiece
	{
		double origin[3];
		std::int32_t dataSize;
		std::int32_t keydataSize;
		std::int32_t solidCount;
		std::int32_t pad;
	};
	static_assert(sizeof(CollidePiece) == 40);

	/// GMX lump LightingLayersLump, at GmxLumpVersion: LightingLayersHeader, then FaceLayers per face, indexed as
	/// the faces lump (7) is and shared by FACES_HDR (58), which has the same faces in the same order, then the
	/// luxel bytes. Each layer is one byte per luxel over the face's lightmap rectangle, (size + 1) by (size + 1),
	/// as stock lightmaps; 255 is fully visible
	struct LightingLayersHeader
	{
		std::int32_t faceCount;
		std::int32_t pad;
	};

	struct FaceLayers
	{
		/// byte offsets past the FaceLayers table, -1 for a layer the face doesn't have
		std::int32_t sunVisibility;
		std::int32_t skyVisibility;
	};
	static_assert(sizeof(FaceLayers) == 8);
}
