#pragma once

// GMX BSP revision 1 in memory, for vbsp, vvis and vrad (gmxbsp.h).
// Load reads a GMX file, or a stock one widened to GMX's records. Write writes GMX. NarrowToStock
// writes stock again, exactly unless asked to round.
//
// Changed lumps live in typed vectors with gmxbsp.h's records. Every other stock lump is kept as
// its bytes, uncompressed, with its version. A tool that changes a few lumps loads, edits those
// and writes, and the rest goes back as it was.

#include "gmxbsp.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace gmxbsp
{
	using Bytes = std::vector<std::uint8_t>;

	/// A lump kept as its bytes
	struct RawLump
	{
		Bytes data;
		std::int32_t version = 0;
		/// LZMA compressed in the file it came from, and written back that way
		bool compressed = false;
	};

	/// The stock doccluderpolydata_t
	struct OccluderPoly
	{
		std::int32_t firstVertexIndex;
		std::int32_t vertexCount;
		std::int32_t planenum;
	};
	static_assert(sizeof(OccluderPoly) == 12);

	struct OcclusionData
	{
		std::vector<Occluder> occluders;
		std::vector<OccluderPoly> polys;
		/// into the vertexes lump
		std::vector<std::int32_t> vertexIndices;
	};

	/// One piece of a model's collision: stock solids (each an int size, then its data) and key text,
	/// relative to origin
	struct CollidePieceData
	{
		double origin[3] = { 0, 0, 0 };
		std::int32_t solidCount = 0;
		Bytes data;
		Bytes keydata;
	};

	struct CollideModelData
	{
		std::int32_t modelIndex = 0;
		std::vector<CollidePieceData> pieces;
	};

	using Name128 = std::array<char, 128>;

	struct StaticPropsData
	{
		std::vector<Name128> names;
		std::vector<std::uint32_t> leaves;
		std::vector<StaticProp> props;
	};

	struct DetailPropsData
	{
		std::vector<Name128> models;
		/// stock DetailSpriteDictLump_t, unchanged
		std::vector<std::array<std::uint8_t, 32>> sprites;
		std::vector<DetailProp> props;
	};

	/// A game lump kept as its payload: anything but sprp and dprp at GMX's versions
	struct GameLumpData
	{
		std::int32_t id = 0;
		std::uint16_t flags = 0;
		std::uint16_t version = 0;
		Bytes data;
	};

	struct LightingLayersData
	{
		/// empty, or one per face
		std::vector<FaceLayers> faces;
		Bytes luxels;
	};

	inline constexpr std::int32_t StaticPropsId = ('s' << 24) | ('p' << 16) | ('r' << 8) | 'p';
	inline constexpr std::int32_t DetailPropsId = ('d' << 24) | ('p' << 16) | ('r' << 8) | 'p';

	struct Map
	{
		/// what Load read: a GMX file, or a stock one widened
		bool loadedGmx = false;
		/// the stock BSP version, for narrowing (GMod writes 20)
		std::int32_t stockBspVersion = 20;
		std::int32_t mapRevision = 0;
		std::int32_t gmxVersion = Revision;
		std::int32_t flags = 0;
		double coreMins[3] = { 0, 0, 0 };
		double coreMaxs[3] = { 0, 0, 0 };

		/// Lumps revision 1 doesn't change (entities, texdata, visibility, lighting, pakfile, ...),
		/// and PhysDisp. For changed lumps only `compressed` is used
		RawLump stock[StockLumps];
		/// The stock version a changed lump had when widened, -1 when not known. Narrowing writes it
		std::int32_t stockVersions[StockLumps];

		std::vector<Plane> planes;
		std::vector<Vertex> vertexes;
		std::vector<Node> nodes;
		std::vector<TexInfo> texinfo;
		std::vector<Face> faces;
		std::vector<Face> origFaces;
		std::vector<Face> facesHdr;
		std::vector<Leaf> leafs;
		std::vector<Edge> edges;
		std::vector<Model> models;
		std::vector<WorldLight> worldLights;
		std::vector<WorldLight> worldLightsHdr;
		std::vector<LeafFace> leafFaces;
		std::vector<LeafBrush> leafBrushes;
		std::vector<BrushSide> brushSides;
		std::vector<AreaPortal> areaPortals;
		std::vector<ClipPortalVert> clipPortalVerts;
		std::vector<DispInfo> dispInfo;
		std::vector<VertNormalIndex> vertNormalIndices;
		std::vector<LeafAmbientIndex> leafAmbientIndex;
		std::vector<LeafAmbientIndex> leafAmbientIndexHdr;
		std::vector<LeafAmbientLighting> leafAmbientLighting;
		std::vector<LeafAmbientLighting> leafAmbientLightingHdr;
		std::vector<LeafWaterData> leafWaterData;
		std::vector<Primitive> primitives;
		std::vector<PrimVert> primVerts;
		std::vector<PrimIndex> primIndices;
		std::vector<Cubemap> cubemaps;
		std::vector<Overlay> overlays;
		std::vector<WaterOverlay> waterOverlays;
		std::vector<LeafMinDistToWater> leafMinDistToWater;
		OcclusionData occlusion;
		std::vector<CollideModelData> physCollide;

		/// Game lumps in file order. sprp and dprp at GMX's versions are typed below and have an
		/// empty entry here holding their place
		std::vector<GameLumpData> gameLumps;
		StaticPropsData staticProps;
		DetailPropsData detailProps;

		LightingLayersData lightingLayers;
		/// GMX lumps this library doesn't know (ids other than 0), as stored
		RawLump gmxLumps[GmxLumps];

		Map();
	};

	enum class Format
	{
		Unknown,
		Stock,
		Gmx,
	};

	Format Detect(const void *data, std::size_t size);
	Format DetectFile(const char *path);

	struct LoadOptions
	{
		/// Leave out what this library can't widen (the old per-leaf ambient lighting, static and detail props at other
		/// versions) instead of failing: for reading what's needed from any stock map
		bool skipUnwidened = false;
	};

	bool Load(const char *path, Map &map, std::string *error = nullptr, const LoadOptions &options = {});
	bool LoadMemory(const void *data, std::size_t size, Map &map, std::string *error = nullptr, const LoadOptions &options = {});

	bool Write(const char *path, const Map &map, std::string *error = nullptr);
	bool WriteMemory(const Map &map, Bytes &out, std::string *error = nullptr);

	/// A stock BSP from the map. Without lossy it fails, saying why, on anything stock can't hold
	/// exactly: positions that aren't floats, collision in pieces, light modes, lighting layers.
	/// With lossy it rounds instead (vvis and vrad reading a far map, say)
	bool NarrowToStock(const Map &map, bool lossy, Bytes &out, std::string *error = nullptr);
	bool WriteStock(const char *path, const Map &map, bool lossy, std::string *error = nullptr);

	/// Whether the map narrows to stock exactly, and if not, the first reason
	bool FitsStock(const Map &map, std::string *why = nullptr);

	/// The first record that differs between two maps, or empty when they hold the same data
	std::string Compare(const Map &a, const Map &b);

	/// Every gmxbsp.h lump number with a GMX layout (gmxbsp::StockLumpId)
	bool IsChangedLump(int lump);
}
