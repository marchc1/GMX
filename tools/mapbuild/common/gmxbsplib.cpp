// GMX BSP revision 1: loading, writing, and widening and narrowing against stock (gmxbsplib.h)

#include "gmxbsplib.h"

#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>

#if !defined( _WIN32 )
// off_t is 64-bit on 64-bit Linux
#define _fseeki64 fseeko
#define _ftelli64 ftello
#endif

// common/lzma/lzma.cpp
unsigned char *LZMA_Compress( unsigned char *pInput, unsigned int inputSize, unsigned int *pOutputSize );
bool LZMA_Uncompress( unsigned char *pInBuffer, unsigned char **ppOutBuffer, unsigned int *pOutSize );

namespace gmxbsp
{
	namespace
	{
		constexpr int EntitiesLump = 0;
		constexpr int PakfileLump = 40;
		constexpr int StockHeaderSize = 0x40C;
		constexpr std::size_t LumpAlign = 16;
		constexpr std::size_t GameLumpAlign = 8;
		constexpr std::int64_t StockOffsetLimit = 0x7FFFFFFF;
		constexpr int StaticPropNameLength = 128;

		const char *const s_LumpNames[StockLumps] = {
			"ENTITIES", "PLANES", "TEXDATA", "VERTEXES", "VISIBILITY", "NODES", "TEXINFO", "FACES", "LIGHTING",
			"OCCLUSION", "LEAFS", "FACEIDS", "EDGES", "SURFEDGES", "MODELS", "WORLDLIGHTS", "LEAFFACES",
			"LEAFBRUSHES", "BRUSHES", "BRUSHSIDES", "AREAS", "AREAPORTALS", "PORTALS", "CLUSTERS", "PORTALVERTS",
			"CLUSTERPORTALS", "DISPINFO", "ORIGINALFACES", "PHYSDISP", "PHYSCOLLIDE", "VERTNORMALS",
			"VERTNORMALINDICES", "DISP_LIGHTMAP_ALPHAS", "DISP_VERTS", "DISP_LIGHTMAP_SAMPLE_POSITIONS",
			"GAME_LUMP", "LEAFWATERDATA", "PRIMITIVES", "PRIMVERTS", "PRIMINDICES", "PAKFILE", "CLIPPORTALVERTS",
			"CUBEMAPS", "TEXDATA_STRING_DATA", "TEXDATA_STRING_TABLE", "OVERLAYS", "LEAFMINDISTTOWATER",
			"FACE_MACRO_TEXTURE_INFO", "DISP_TRIS", "PHYSCOLLIDESURFACE", "WATEROVERLAYS",
			"LEAF_AMBIENT_INDEX_HDR", "LEAF_AMBIENT_INDEX", "LIGHTING_HDR", "WORLDLIGHTS_HDR",
			"LEAF_AMBIENT_LIGHTING_HDR", "LEAF_AMBIENT_LIGHTING", "XZIPPAKFILE", "FACES_HDR", "MAP_FLAGS",
			"OVERLAY_FADES", "OVERLAY_SYSTEM_LEVELS", "PHYSLEVEL", "DISP_MULTIBLEND",
		};

		// The stock layouts, as patch-7's bspfile.h and gamebspfile.h, packed with their padding named
#pragma pack( push, 1 )
		namespace stock
		{
			struct Plane { float normal[3]; float dist; std::int32_t type; };
			struct Vertex { float point[3]; };
			struct Node { std::int32_t planenum; std::int32_t children[2]; std::int16_t mins[3], maxs[3]; std::uint16_t firstface, numfaces; std::int16_t area; std::int16_t pad; };
			struct TexInfo { float textureVecs[2][4]; float lightmapVecs[2][4]; std::int32_t flags, texdata; };
			struct Face
			{
				std::uint16_t planenum; std::uint8_t side, onNode; std::int32_t firstedge;
				std::int16_t numedges, texinfo, dispinfo, surfaceFogVolumeID; std::uint8_t styles[4]; std::int32_t lightofs;
				float area; std::int32_t lightmapMins[2], lightmapSize[2]; std::int32_t origFace;
				std::uint16_t numPrims, firstPrimID; std::uint32_t smoothingGroups;
			};
			struct Leaf
			{
				std::int32_t contents; std::int16_t cluster; std::uint16_t areaFlags; std::int16_t mins[3], maxs[3];
				std::uint16_t firstleafface, numleaffaces, firstleafbrush, numleafbrushes; std::int16_t leafWaterDataID; std::int16_t pad;
			};
			struct Edge { std::uint16_t v[2]; };
			struct Model { float mins[3], maxs[3], origin[3]; std::int32_t headnode, firstface, numfaces; };
			struct WorldLightTail
			{
				std::int32_t cluster, type, style; float stopdot, stopdot2, exponent, radius, constantAttn, linearAttn, quadraticAttn;
				std::int32_t flags, texinfo, owner;
			};
			struct WorldLight0 { float origin[3], intensity[3], normal[3]; WorldLightTail t; };
			struct WorldLight1 { float origin[3], intensity[3], normal[3], shadowCastOffset[3]; WorldLightTail t; };
			struct BrushSide { std::uint16_t planenum; std::int16_t texinfo, dispinfo; std::uint8_t bevel, thin; };
			struct AreaPortal { std::uint16_t portalKey, otherArea, firstClipPortalVert, numClipPortalVerts; std::int32_t planenum; };
			struct DispSub { std::uint16_t neighbor; std::uint8_t orientation, span, neighborSpan, pad; };
			struct DispCorner { std::uint16_t neighbors[4]; std::uint8_t count, pad; };
			struct DispInfo
			{
				float startPosition[3]; std::int32_t dispVertStart, dispTriStart, power, minTess; float smoothingAngle;
				std::int32_t contents; std::uint16_t mapFace, pad0; std::int32_t lightmapAlphaStart, lightmapSamplePositionStart;
				DispSub edges[4][2]; DispCorner corners[4]; std::uint32_t allowedVerts[AllowedVertsWords];
			};
			struct LeafWaterData { float surfaceZ, minZ; std::int16_t surfaceTexInfoID; std::int16_t pad; };
			struct Primitive { std::uint8_t type, pad; std::uint16_t firstIndex, indexCount, firstVert, vertCount; };
			struct Cubemap { std::int32_t origin[3]; std::int32_t size; };
			template <int N> struct Overlay
			{
				std::int32_t id; std::int16_t texInfo; std::uint16_t faceCountAndRenderOrder; std::int32_t faces[N];
				float u[2], v[2]; float uvPoints[4][3]; float origin[3]; float basisNormal[3];
			};
			struct AmbientIndex { std::uint16_t count, first; };
			struct AmbientLighting { std::uint8_t cube[24]; std::uint8_t x, y, z, pad; };
			struct Occluder1 { std::int32_t flags, firstPoly, polyCount; float mins[3], maxs[3]; };
			struct Occluder2 { std::int32_t flags, firstPoly, polyCount; float mins[3], maxs[3]; std::int32_t area; };
			struct PhysModel { std::int32_t modelIndex, dataSize, keydataSize, solidCount; };
			struct GameLump { std::int32_t id; std::uint16_t flags, version; std::int32_t fileofs, filelen; };
			// GMod's v10: the byte after m_Solid is padding, the flags are the uint
			struct StaticProp10
			{
				float origin[3]; float angles[3]; std::uint16_t propType, firstLeaf, leafCount; std::uint8_t solid, pad;
				std::int32_t skin; float fadeMinDist, fadeMaxDist; float lightingOrigin[3]; float forcedFadeScale;
				std::uint16_t minDXLevel, maxDXLevel; std::uint32_t flags; std::uint16_t lightmapResolutionX, lightmapResolutionY;
			};
			struct DetailProp
			{
				float origin[3]; float angles[3]; std::uint16_t detailModel, leaf; std::uint8_t lighting[4]; std::uint32_t lightStyles;
				std::uint8_t lightStyleCount, swayAmount, shapeAngle, shapeSize, orientation, pad2[3], type, pad3[3]; float scale;
			};
		}
#pragma pack( pop )

		static_assert(sizeof(stock::Plane) == 20);
		static_assert(sizeof(stock::Node) == 32);
		static_assert(sizeof(stock::TexInfo) == 72);
		static_assert(sizeof(stock::Face) == 56);
		static_assert(sizeof(stock::Leaf) == 32);
		static_assert(sizeof(stock::Model) == 48);
		static_assert(sizeof(stock::WorldLight0) == 88);
		static_assert(sizeof(stock::WorldLight1) == 100);
		static_assert(sizeof(stock::BrushSide) == 8);
		static_assert(sizeof(stock::AreaPortal) == 12);
		static_assert(sizeof(stock::DispInfo) == 176);
		static_assert(sizeof(stock::LeafWaterData) == 12);
		static_assert(sizeof(stock::Primitive) == 10);
		static_assert(sizeof(stock::Overlay<64>) == 352);
		static_assert(sizeof(stock::AmbientLighting) == 28);
		static_assert(sizeof(stock::Occluder2) == 40);
		static_assert(sizeof(stock::StaticProp10) == 72);
		static_assert(sizeof(stock::DetailProp) == 52);

		bool Fail( std::string *error, const char *fmt, ... )
		{
			if ( error )
			{
				char buf[1024];
				va_list args;
				va_start( args, fmt );
				vsnprintf( buf, sizeof( buf ), fmt, args );
				va_end( args );
				*error = buf;
			}
			return false;
		}

		const char *LumpName( int lump )
		{
			return lump >= 0 && lump < StockLumps ? s_LumpNames[lump] : "?";
		}

		std::size_t AlignUp( std::size_t v, std::size_t a )
		{
			return ( v + a - 1 ) / a * a;
		}

		template <class T> void Put( Bytes &b, const T &v )
		{
			const std::uint8_t *p = reinterpret_cast<const std::uint8_t *>( &v );
			b.insert( b.end(), p, p + sizeof( T ) );
		}

		template <class T> void PutVec( Bytes &b, const std::vector<T> &v )
		{
			if ( v.empty() )
				return;
			const std::uint8_t *p = reinterpret_cast<const std::uint8_t *>( v.data() );
			b.insert( b.end(), p, p + v.size() * sizeof( T ) );
		}

		void PutBytes( Bytes &b, const Bytes &v )
		{
			b.insert( b.end(), v.begin(), v.end() );
		}

		void PadTo( Bytes &b, std::size_t start, std::size_t align )
		{
			while ( ( b.size() - start ) % align )
				b.push_back( 0 );
		}

		struct Reader
		{
			const std::uint8_t *p;
			std::size_t size;
			std::size_t pos = 0;

			Reader( const Bytes &b ) : p( b.data() ), size( b.size() ) {}

			bool Take( void *out, std::size_t n )
			{
				if ( n > size - pos )
					return false;
				if ( n )
					memcpy( out, p + pos, n );
				pos += n;
				return true;
			}
			template <class T> bool Get( T &v ) { return Take( &v, sizeof( T ) ); }
			template <class T> bool GetVec( std::vector<T> &v, std::int64_t count )
			{
				if ( count < 0 || (std::uint64_t)count > ( size - pos ) / sizeof( T ) )
					return false;
				v.resize( (std::size_t)count );
				return Take( v.data(), (std::size_t)count * sizeof( T ) );
			}
			bool Align( std::size_t a )
			{
				std::size_t to = AlignUp( pos, a );
				if ( to > size )
					return false;
				pos = to;
				return true;
			}
		};

		template <class T> bool Records( const Bytes &d, std::vector<T> &out, int lump, std::string *error )
		{
			if ( d.size() % sizeof( T ) )
				return Fail( error, "%s: %zu bytes isn't a multiple of %zu", LumpName( lump ), d.size(), sizeof( T ) );
			out.resize( d.size() / sizeof( T ) );
			if ( !d.empty() )
				memcpy( out.data(), d.data(), d.size() );
			return true;
		}

		bool Unpack( const std::uint8_t *raw, std::size_t len, Bytes &out, bool &compressed, const char *what, std::string *error )
		{
			compressed = len >= 17 && !memcmp( raw, "LZMA", 4 );
			if ( !compressed )
			{
				out.assign( raw, raw + len );
				return true;
			}
			// the packed size it gives must be there
			std::uint32_t packed = 0;
			memcpy( &packed, raw + 8, sizeof( packed ) );
			if ( packed > len - 17 )
				return Fail( error, "%s: LZMA data is cut short", what );
			unsigned char *pOut = nullptr;
			unsigned int outSize = 0;
			if ( !LZMA_Uncompress( const_cast<unsigned char *>( raw ), &pOut, &outSize ) )
				return Fail( error, "%s: LZMA data doesn't decompress", what );
			out.assign( pOut, pOut + outSize );
			free( pOut );
			return true;
		}

		bool Compress( const Bytes &in, Bytes &out, std::string *error )
		{
			unsigned int outSize = 0;
			unsigned char *pOut = LZMA_Compress( const_cast<unsigned char *>( in.data() ), (unsigned int)in.size(), &outSize );
			if ( !pOut )
				return Fail( error, "LZMA compression failed" );
			out.assign( pOut, pOut + outSize );
			free( pOut );
			return true;
		}

		template <class T> void CopyArray( T *dst, const T *src, int n )
		{
			for ( int i = 0; i < n; i++ )
				dst[i] = src[i];
		}

		template <class D, class S> void Widen3( D *dst, const S *src )
		{
			dst[0] = (D)src[0];
			dst[1] = (D)src[1];
			dst[2] = (D)src[2];
		}

		//-----------------------------------------------------------------------------
		// Narrowing: each value stock can't hold exactly fails, unless lossy
		//-----------------------------------------------------------------------------
		struct Narrow
		{
			bool lossy;
			std::string *error;
			bool ok = true;

			bool Bad( const char *what, std::size_t index, const char *field, const char *why, double v )
			{
				if ( ok )
				{
					ok = false;
					Fail( error, "%s[%zu].%s = %.17g %s", what, index, field, v, why );
				}
				return false;
			}

			float F( double v, const char *what, std::size_t index, const char *field )
			{
				float f = (float)v;
				if ( !lossy && (double)f != v && v == v )
					Bad( what, index, field, "isn't a float", v );
				return f;
			}

			void F3( float *dst, const double *src, const char *what, std::size_t index, const char *field )
			{
				for ( int k = 0; k < 3; k++ )
					dst[k] = F( src[k], what, index, field );
			}

			// a whole number in T's range. Lossy rounds toward zero and clamps, as vbsp narrows bounds
			template <class T> T I( double v, const char *what, std::size_t index, const char *field )
			{
				const double lo = (double)std::numeric_limits<T>::min(), hi = (double)std::numeric_limits<T>::max();
				if ( !( v >= lo && v <= hi ) || v != std::floor( v ) )
				{
					if ( !lossy )
						Bad( what, index, field, "doesn't fit stock's integer", v );
					if ( !( v == v ) )
						return 0;
					return (T)( v < lo ? lo : v > hi ? hi : v );
				}
				return (T)v;
			}

			// an index or count: never rounded
			template <class T> T Index( std::int64_t v, const char *what, std::size_t index, const char *field )
			{
				if ( v < (std::int64_t)std::numeric_limits<T>::min() || v > (std::int64_t)std::numeric_limits<T>::max() )
				{
					if ( ok )
					{
						ok = false;
						Fail( error, "%s[%zu].%s = %lld doesn't fit stock's %zu bytes", what, index, field, (long long)v, sizeof( T ) );
					}
					return (T)0;
				}
				return (T)v;
			}
		};

		// stock ushort neighbour indices use 0xFFFF for none
		std::int32_t WidenNeighbor( std::uint16_t v )
		{
			return v == 0xFFFF ? -1 : v;
		}

		//-----------------------------------------------------------------------------
		// GMX lump bytes
		//-----------------------------------------------------------------------------
		Bytes SerializeOcclusion( const OcclusionData &o )
		{
			Bytes b;
			Put( b, (std::int32_t)o.occluders.size() );
			Put( b, (std::int32_t)0 );
			PutVec( b, o.occluders );
			Put( b, (std::int32_t)o.polys.size() );
			PutVec( b, o.polys );
			Put( b, (std::int32_t)o.vertexIndices.size() );
			PutVec( b, o.vertexIndices );
			return b;
		}

		bool ParseOcclusion( const Bytes &d, OcclusionData &o, std::string *error )
		{
			Reader r( d );
			std::int32_t n = 0, pad = 0, np = 0, ni = 0;
			if ( !r.Get( n ) || !r.Get( pad ) || !r.GetVec( o.occluders, n ) || !r.Get( np ) || !r.GetVec( o.polys, np ) ||
				!r.Get( ni ) || !r.GetVec( o.vertexIndices, ni ) || r.pos != r.size )
				return Fail( error, "OCCLUSION: doesn't parse as revision 1's occluders, polys and indices" );
			return true;
		}

		Bytes SerializeCollide( const std::vector<CollideModelData> &models )
		{
			Bytes b;
			for ( const CollideModelData &m : models )
			{
				ModelCollide mc = { m.modelIndex, (std::int32_t)m.pieces.size() };
				Put( b, mc );
				for ( const CollidePieceData &p : m.pieces )
				{
					CollidePiece cp = {};
					CopyArray( cp.origin, p.origin, 3 );
					cp.dataSize = (std::int32_t)p.data.size();
					cp.keydataSize = (std::int32_t)p.keydata.size();
					cp.solidCount = p.solidCount;
					Put( b, cp );
					PutBytes( b, p.data );
					PutBytes( b, p.keydata );
					PadTo( b, 0, 8 );
				}
			}
			ModelCollide end = { -1, 0 };
			Put( b, end );
			return b;
		}

		bool ParseCollide( const Bytes &d, std::vector<CollideModelData> &models, std::string *error )
		{
			Reader r( d );
			for ( ;; )
			{
				ModelCollide mc;
				if ( !r.Get( mc ) )
					return Fail( error, "PHYSCOLLIDE: no {-1, 0} at the end" );
				if ( mc.modelIndex == -1 )
					break;
				if ( mc.pieceCount < 0 || (std::uint64_t)mc.pieceCount > ( r.size - r.pos ) / sizeof( CollidePiece ) )
					return Fail( error, "PHYSCOLLIDE: model %d has %d pieces", mc.modelIndex, mc.pieceCount );
				CollideModelData m;
				m.modelIndex = mc.modelIndex;
				m.pieces.resize( mc.pieceCount );
				for ( CollidePieceData &p : m.pieces )
				{
					CollidePiece cp;
					if ( !r.Get( cp ) || cp.dataSize < 0 || cp.keydataSize < 0 || !r.GetVec( p.data, cp.dataSize ) || !r.GetVec( p.keydata, cp.keydataSize ) || !r.Align( 8 ) )
						return Fail( error, "PHYSCOLLIDE: model %d's pieces run past the lump", mc.modelIndex );
					CopyArray( p.origin, cp.origin, 3 );
					p.solidCount = cp.solidCount;
				}
				models.push_back( std::move( m ) );
			}
			if ( r.pos != r.size )
				return Fail( error, "PHYSCOLLIDE: %zu bytes after {-1, 0}", r.size - r.pos );
			return true;
		}

		Bytes SerializeLayers( const LightingLayersData &l )
		{
			Bytes b;
			if ( l.faces.empty() && l.luxels.empty() )
				return b;
			LightingLayersHeader h = { (std::int32_t)l.faces.size(), 0 };
			Put( b, h );
			PutVec( b, l.faces );
			PutBytes( b, l.luxels );
			return b;
		}

		bool ParseLayers( const Bytes &d, LightingLayersData &l, std::string *error )
		{
			Reader r( d );
			LightingLayersHeader h;
			if ( !r.Get( h ) || !r.GetVec( l.faces, h.faceCount ) )
				return Fail( error, "LIGHTING_LAYERS: its face table doesn't fit" );
			l.luxels.assign( d.begin() + r.pos, d.end() );
			return true;
		}

		Bytes SerializeStaticProps( const StaticPropsData &s )
		{
			Bytes b;
			Put( b, (std::int32_t)s.names.size() );
			PutVec( b, s.names );
			Put( b, (std::int32_t)s.leaves.size() );
			PutVec( b, s.leaves );
			Put( b, (std::int32_t)s.props.size() );
			PadTo( b, 0, 8 );
			PutVec( b, s.props );
			return b;
		}

		bool ParseStaticProps( const Bytes &d, StaticPropsData &s, std::string *error )
		{
			Reader r( d );
			std::int32_t n = 0, nl = 0, np = 0;
			if ( !r.Get( n ) || !r.GetVec( s.names, n ) || !r.Get( nl ) || !r.GetVec( s.leaves, nl ) || !r.Get( np ) || !r.Align( 8 ) ||
				!r.GetVec( s.props, np ) || r.pos != r.size )
				return Fail( error, "sprp: doesn't parse as version 0x10A" );
			return true;
		}

		Bytes SerializeDetailProps( const DetailPropsData &s )
		{
			Bytes b;
			Put( b, (std::int32_t)s.models.size() );
			PutVec( b, s.models );
			Put( b, (std::int32_t)s.sprites.size() );
			PutVec( b, s.sprites );
			Put( b, (std::int32_t)s.props.size() );
			PadTo( b, 0, 8 );
			PutVec( b, s.props );
			return b;
		}

		bool ParseDetailProps( const Bytes &d, DetailPropsData &s, std::string *error )
		{
			Reader r( d );
			std::int32_t nm = 0, ns = 0, np = 0;
			if ( !r.Get( nm ) || !r.GetVec( s.models, nm ) || !r.Get( ns ) || !r.GetVec( s.sprites, ns ) || !r.Get( np ) || !r.Align( 8 ) ||
				!r.GetVec( s.props, np ) || r.pos != r.size )
				return Fail( error, "dprp: doesn't parse as version 0x104" );
			return true;
		}

		bool IsTypedStaticProps( const GameLumpData &g ) { return g.id == StaticPropsId && g.version == StaticPropsVersion; }
		bool IsTypedDetailProps( const GameLumpData &g ) { return g.id == DetailPropsId && g.version == DetailPropsVersion; }

		// The game lump at GmxLumpVersion: offsets from the start of the lump
		Bytes SerializeGameLumps( const Map &map )
		{
			std::vector<Bytes> payloads;
			for ( const GameLumpData &g : map.gameLumps )
			{
				if ( IsTypedStaticProps( g ) )
					payloads.push_back( SerializeStaticProps( map.staticProps ) );
				else if ( IsTypedDetailProps( g ) )
					payloads.push_back( SerializeDetailProps( map.detailProps ) );
				else
					payloads.push_back( g.data );
			}
			Bytes b;
			if ( map.gameLumps.empty() )
				return b;
			Put( b, (std::int32_t)map.gameLumps.size() );
			Put( b, (std::int32_t)0 );
			std::size_t dirAt = b.size();
			b.resize( b.size() + map.gameLumps.size() * sizeof( GameLumpEntry ) );
			for ( std::size_t i = 0; i < map.gameLumps.size(); i++ )
			{
				PadTo( b, 0, GameLumpAlign );
				GameLumpEntry e = {};
				e.id = map.gameLumps[i].id;
				e.flags = (std::uint16_t)( map.gameLumps[i].flags & ~1 );
				e.version = map.gameLumps[i].version;
				e.offset = payloads[i].empty() ? 0 : (std::int64_t)b.size();
				e.length = (std::int64_t)payloads[i].size();
				memcpy( b.data() + dirAt + i * sizeof( GameLumpEntry ), &e, sizeof( e ) );
				PutBytes( b, payloads[i] );
			}
			return b;
		}

		bool ReadGamePayload( const std::uint8_t *base, std::size_t baseSize, std::int64_t ofs, std::int64_t len, bool compressed, Bytes &out, std::string *error )
		{
			if ( len <= 0 )
			{
				out.clear();
				return true;
			}
			if ( ofs < 0 || (std::uint64_t)ofs > baseSize || (std::uint64_t)len > baseSize - (std::uint64_t)ofs )
				return Fail( error, "GAME_LUMP: an entry runs past its data" );
			bool wasCompressed = false;
			if ( !Unpack( base + ofs, (std::size_t)len, out, wasCompressed, "GAME_LUMP entry", error ) )
				return false;
			if ( compressed && !wasCompressed )
				return Fail( error, "GAME_LUMP: an entry flagged compressed isn't LZMA" );
			return true;
		}

		bool ParseGameLumps( const Bytes &d, Map &map, std::string *error )
		{
			if ( d.empty() )
				return true;
			Reader r( d );
			std::int32_t count = 0, pad = 0;
			std::vector<GameLumpEntry> dir;
			if ( !r.Get( count ) || !r.Get( pad ) || !r.GetVec( dir, count ) )
				return Fail( error, "GAME_LUMP: directory doesn't fit" );
			for ( const GameLumpEntry &e : dir )
			{
				GameLumpData g;
				g.id = e.id;
				g.flags = (std::uint16_t)( e.flags & ~1 );
				g.version = e.version;
				if ( !ReadGamePayload( d.data(), d.size(), e.offset, e.length, ( e.flags & 1 ) != 0, g.data, error ) )
					return false;
				if ( IsTypedStaticProps( g ) )
				{
					if ( !ParseStaticProps( g.data, map.staticProps, error ) )
						return false;
					g.data.clear();
				}
				else if ( IsTypedDetailProps( g ) )
				{
					if ( !ParseDetailProps( g.data, map.detailProps, error ) )
						return false;
					g.data.clear();
				}
				map.gameLumps.push_back( std::move( g ) );
			}
			return true;
		}

		// A changed lump's GMX bytes
		Bytes SerializeChanged( const Map &m, int lump )
		{
			Bytes b;
			switch ( lump )
			{
			case PlanesLump: PutVec( b, m.planes ); break;
			case VertexesLump: PutVec( b, m.vertexes ); break;
			case NodesLump: PutVec( b, m.nodes ); break;
			case TexInfoLump: PutVec( b, m.texinfo ); break;
			case FacesLump: PutVec( b, m.faces ); break;
			case OriginalFacesLump: PutVec( b, m.origFaces ); break;
			case FacesHdrLump: PutVec( b, m.facesHdr ); break;
			case OcclusionLump: b = SerializeOcclusion( m.occlusion ); break;
			case LeafsLump: PutVec( b, m.leafs ); break;
			case EdgesLump: PutVec( b, m.edges ); break;
			case ModelsLump: PutVec( b, m.models ); break;
			case WorldLightsLump: PutVec( b, m.worldLights ); break;
			case WorldLightsHdrLump: PutVec( b, m.worldLightsHdr ); break;
			case LeafFacesLump: PutVec( b, m.leafFaces ); break;
			case LeafBrushesLump: PutVec( b, m.leafBrushes ); break;
			case BrushSidesLump: PutVec( b, m.brushSides ); break;
			case AreaPortalsLump: PutVec( b, m.areaPortals ); break;
			case ClipPortalVertsLump: PutVec( b, m.clipPortalVerts ); break;
			case DispInfoLump: PutVec( b, m.dispInfo ); break;
			case VertNormalIndicesLump: PutVec( b, m.vertNormalIndices ); break;
			case LeafAmbientIndexLump: PutVec( b, m.leafAmbientIndex ); break;
			case LeafAmbientIndexHdrLump: PutVec( b, m.leafAmbientIndexHdr ); break;
			case LeafAmbientLightingLump: PutVec( b, m.leafAmbientLighting ); break;
			case LeafAmbientLightingHdrLump: PutVec( b, m.leafAmbientLightingHdr ); break;
			case LeafWaterDataLump: PutVec( b, m.leafWaterData ); break;
			case PrimitivesLump: PutVec( b, m.primitives ); break;
			case PrimVertsLump: PutVec( b, m.primVerts ); break;
			case PrimIndicesLump: PutVec( b, m.primIndices ); break;
			case CubemapsLump: PutVec( b, m.cubemaps ); break;
			case OverlaysLump: PutVec( b, m.overlays ); break;
			case WaterOverlaysLump: PutVec( b, m.waterOverlays ); break;
			case LeafMinDistToWaterLump: PutVec( b, m.leafMinDistToWater ); break;
			case PhysCollideLump: if ( !m.physCollide.empty() ) b = SerializeCollide( m.physCollide ); break;
			case GameLump: b = SerializeGameLumps( m ); break;
			}
			return b;
		}

		bool ParseChanged( Map &m, int lump, const Bytes &d, std::string *error )
		{
			switch ( lump )
			{
			case PlanesLump: return Records( d, m.planes, lump, error );
			case VertexesLump: return Records( d, m.vertexes, lump, error );
			case NodesLump: return Records( d, m.nodes, lump, error );
			case TexInfoLump: return Records( d, m.texinfo, lump, error );
			case FacesLump: return Records( d, m.faces, lump, error );
			case OriginalFacesLump: return Records( d, m.origFaces, lump, error );
			case FacesHdrLump: return Records( d, m.facesHdr, lump, error );
			case OcclusionLump: return d.empty() || ParseOcclusion( d, m.occlusion, error );
			case LeafsLump: return Records( d, m.leafs, lump, error );
			case EdgesLump: return Records( d, m.edges, lump, error );
			case ModelsLump: return Records( d, m.models, lump, error );
			case WorldLightsLump: return Records( d, m.worldLights, lump, error );
			case WorldLightsHdrLump: return Records( d, m.worldLightsHdr, lump, error );
			case LeafFacesLump: return Records( d, m.leafFaces, lump, error );
			case LeafBrushesLump: return Records( d, m.leafBrushes, lump, error );
			case BrushSidesLump: return Records( d, m.brushSides, lump, error );
			case AreaPortalsLump: return Records( d, m.areaPortals, lump, error );
			case ClipPortalVertsLump: return Records( d, m.clipPortalVerts, lump, error );
			case DispInfoLump: return Records( d, m.dispInfo, lump, error );
			case VertNormalIndicesLump: return Records( d, m.vertNormalIndices, lump, error );
			case LeafAmbientIndexLump: return Records( d, m.leafAmbientIndex, lump, error );
			case LeafAmbientIndexHdrLump: return Records( d, m.leafAmbientIndexHdr, lump, error );
			case LeafAmbientLightingLump: return Records( d, m.leafAmbientLighting, lump, error );
			case LeafAmbientLightingHdrLump: return Records( d, m.leafAmbientLightingHdr, lump, error );
			case LeafWaterDataLump: return Records( d, m.leafWaterData, lump, error );
			case PrimitivesLump: return Records( d, m.primitives, lump, error );
			case PrimVertsLump: return Records( d, m.primVerts, lump, error );
			case PrimIndicesLump: return Records( d, m.primIndices, lump, error );
			case CubemapsLump: return Records( d, m.cubemaps, lump, error );
			case OverlaysLump: return Records( d, m.overlays, lump, error );
			case WaterOverlaysLump: return Records( d, m.waterOverlays, lump, error );
			case LeafMinDistToWaterLump: return Records( d, m.leafMinDistToWater, lump, error );
			case PhysCollideLump: return d.empty() || ParseCollide( d, m.physCollide, error );
			case GameLump: return ParseGameLumps( d, m, error );
			}
			return Fail( error, "%s: no GMX layout", LumpName( lump ) );
		}

		//-----------------------------------------------------------------------------
		// Widening stock lumps
		//-----------------------------------------------------------------------------
		template <class S> bool StockRecords( const Bytes &d, std::vector<S> &out, int lump, std::string *error )
		{
			return Records( d, out, lump, error );
		}

		void WidenFace( const stock::Face &s, Face &g )
		{
			g = {};
			g.planenum = s.planenum;
			g.side = s.side;
			g.onNode = s.onNode;
			g.firstedge = s.firstedge;
			g.numedges = s.numedges;
			g.texinfo = s.texinfo;
			g.dispinfo = s.dispinfo;
			g.surfaceFogVolumeID = s.surfaceFogVolumeID;
			CopyArray( g.styles, s.styles, 4 );
			g.lightofs = s.lightofs;
			g.area = s.area;
			g.lightmapMins[0] = s.lightmapMins[0];
			g.lightmapMins[1] = s.lightmapMins[1];
			CopyArray( g.lightmapSize, s.lightmapSize, 2 );
			g.origFace = s.origFace;
			g.numPrims = ( s.numPrims & 0x7FFFu ) | ( (std::uint32_t)( s.numPrims >> 15 ) << 31 );
			g.firstPrimID = s.firstPrimID;
			g.smoothingGroups = s.smoothingGroups;
			g.lightingLayers = s.lightofs != -1 ? LightmapLayer : 0;
		}

		void WidenWorldLight( const float *origin, const float *intensity, const float *normal, const float *shadow, const stock::WorldLightTail &t, WorldLight &g )
		{
			g = {};
			Widen3( g.origin, origin );
			CopyArray( g.intensity, intensity, 3 );
			CopyArray( g.normal, normal, 3 );
			if ( shadow )
				CopyArray( g.shadowCastOffset, shadow, 3 );
			g.cluster = t.cluster;
			g.type = t.type;
			g.style = t.style;
			g.stopdot = t.stopdot;
			g.stopdot2 = t.stopdot2;
			g.exponent = t.exponent;
			g.radius = t.radius;
			g.constantAttn = t.constantAttn;
			g.linearAttn = t.linearAttn;
			g.quadraticAttn = t.quadraticAttn;
			g.flags = t.flags;
			g.texinfo = t.texinfo;
			g.owner = t.owner;
			g.lightMode = BakedLight;
		}

		bool WidenWorldLights( const RawLump &l, std::vector<WorldLight> &out, int lump, std::string *error )
		{
			if ( l.data.empty() )
				return true;
			if ( l.version == 1 )
			{
				std::vector<stock::WorldLight1> s;
				if ( !StockRecords( l.data, s, lump, error ) )
					return false;
				out.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
					WidenWorldLight( s[i].origin, s[i].intensity, s[i].normal, s[i].shadowCastOffset, s[i].t, out[i] );
				return true;
			}
			if ( l.version != 0 )
				return Fail( error, "%s version %d", LumpName( lump ), l.version );
			std::vector<stock::WorldLight0> s;
			if ( !StockRecords( l.data, s, lump, error ) )
				return false;
			out.resize( s.size() );
			for ( std::size_t i = 0; i < s.size(); i++ )
				WidenWorldLight( s[i].origin, s[i].intensity, s[i].normal, nullptr, s[i].t, out[i] );
			return true;
		}

		template <int N, class G> void WidenOverlay( const stock::Overlay<N> &s, G &g )
		{
			g = {};
			g.id = s.id;
			g.texInfo = s.texInfo;
			g.faceCountAndRenderOrder = s.faceCountAndRenderOrder;
			CopyArray( g.faces, s.faces, N );
			CopyArray( g.u, s.u, 2 );
			CopyArray( g.v, s.v, 2 );
			for ( int k = 0; k < 4; k++ )
				CopyArray( g.uvPoints[k], s.uvPoints[k], 3 );
			Widen3( g.origin, s.origin );
			CopyArray( g.basisNormal, s.basisNormal, 3 );
		}

		// Stock stores ambient sample positions as fractions of the leaf's box, out of 255
		double AmbientPosition( std::uint8_t b, double mins, double maxs )
		{
			return mins + ( maxs - mins ) * ( b / 255.0 );
		}

		bool WidenAmbient( const RawLump &l, const RawLump &index, const std::vector<Leaf> &leafs, std::vector<LeafAmbientIndex> &outIndex,
			std::vector<LeafAmbientLighting> &out, int lump, bool skipOld, std::string *error )
		{
			std::vector<stock::AmbientIndex> idx;
			if ( !StockRecords( index.data, idx, lump == LeafAmbientLightingLump ? LeafAmbientIndexLump : LeafAmbientIndexHdrLump, error ) )
				return false;
			outIndex.resize( idx.size() );
			for ( std::size_t i = 0; i < idx.size(); i++ )
				outIndex[i] = { idx[i].count, idx[i].first };
			if ( l.data.empty() )
				return true;
			if ( l.version != 1 )
			{
				if ( skipOld )
				{
					outIndex.clear();
					return true;
				}
				return Fail( error, "%s version %d: the old per-leaf ambient format isn't supported", LumpName( lump ), l.version );
			}
			if ( idx.size() != leafs.size() )
				return Fail( error, "%s: %zu index entries for %zu leafs", LumpName( lump ), idx.size(), leafs.size() );
			std::vector<stock::AmbientLighting> s;
			if ( !StockRecords( l.data, s, lump, error ) )
				return false;
			out.resize( s.size() );
			std::size_t k = 0;
			for ( std::size_t leaf = 0; leaf < leafs.size(); leaf++ )
			{
				for ( int c = 0; c < idx[leaf].count; c++, k++ )
				{
					if ( k >= s.size() )
						return Fail( error, "%s: index counts run past the samples", LumpName( lump ) );
					LeafAmbientLighting &g = out[k];
					g = {};
					CopyArray( g.cube, s[k].cube, 24 );
					const std::uint8_t b[3] = { s[k].x, s[k].y, s[k].z };
					for ( int a = 0; a < 3; a++ )
						g.position[a] = AmbientPosition( b[a], leafs[leaf].mins[a], leafs[leaf].maxs[a] );
				}
			}
			if ( k != s.size() )
				return Fail( error, "%s: index counts sum to %zu, the lump holds %zu samples", LumpName( lump ), k, s.size() );
			return true;
		}

		bool WidenStockLump( Map &m, int lump, const LoadOptions &options, std::string *error )
		{
			const Bytes &d = m.stock[lump].data;
			switch ( lump )
			{
			case PlanesLump:
			{
				std::vector<stock::Plane> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.planes.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
				{
					Plane &g = m.planes[i];
					g = {};
					Widen3( g.normal, s[i].normal );
					g.dist = s[i].dist;
					g.type = s[i].type;
				}
				return true;
			}
			case VertexesLump:
			case PrimVertsLump:
			case ClipPortalVertsLump:
			{
				std::vector<stock::Vertex> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				std::vector<Vertex> &out = lump == VertexesLump ? m.vertexes : lump == PrimVertsLump ? m.primVerts : m.clipPortalVerts;
				out.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
					Widen3( out[i].point, s[i].point );
				return true;
			}
			case NodesLump:
			{
				std::vector<stock::Node> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.nodes.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
				{
					Node &g = m.nodes[i];
					g = {};
					g.planenum = s[i].planenum;
					CopyArray( g.children, s[i].children, 2 );
					Widen3( g.mins, s[i].mins );
					Widen3( g.maxs, s[i].maxs );
					g.firstface = s[i].firstface;
					g.numfaces = s[i].numfaces;
					g.area = s[i].area;
				}
				return true;
			}
			case TexInfoLump:
			{
				std::vector<stock::TexInfo> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.texinfo.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
				{
					TexInfo &g = m.texinfo[i];
					g = {};
					for ( int j = 0; j < 2; j++ )
						for ( int k = 0; k < 4; k++ )
						{
							g.textureVecs[j][k] = s[i].textureVecs[j][k];
							g.lightmapVecs[j][k] = s[i].lightmapVecs[j][k];
						}
					g.flags = s[i].flags;
					g.texdata = s[i].texdata;
				}
				return true;
			}
			case FacesLump:
			case OriginalFacesLump:
			case FacesHdrLump:
			{
				std::vector<stock::Face> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				std::vector<Face> &out = lump == FacesLump ? m.faces : lump == OriginalFacesLump ? m.origFaces : m.facesHdr;
				out.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
					WidenFace( s[i], out[i] );
				return true;
			}
			case OcclusionLump:
			{
				if ( d.empty() )
					return true;
				Reader r( d );
				std::int32_t n = 0;
				if ( !r.Get( n ) )
					return Fail( error, "OCCLUSION: empty" );
				int version = m.stock[lump].version;
				if ( version != 1 && version != 2 )
					return Fail( error, "OCCLUSION version %d", version );
				std::size_t occluderSize = version == 2 ? sizeof( stock::Occluder2 ) : sizeof( stock::Occluder1 );
				if ( n > 0 && (std::uint64_t)n > ( r.size - r.pos ) / occluderSize )
					return Fail( error, "OCCLUSION: %d occluders don't fit the lump", n );
				m.occlusion.occluders.resize( n < 0 ? 0 : n );
				for ( std::int32_t i = 0; i < n; i++ )
				{
					stock::Occluder2 s = {};
					bool got = version == 2 ? r.Get( s ) : r.Take( &s, sizeof( stock::Occluder1 ) );
					if ( !got )
						return Fail( error, "OCCLUSION: occluders run past the lump" );
					Occluder &g = m.occlusion.occluders[i];
					g = {};
					g.flags = s.flags;
					g.firstPoly = s.firstPoly;
					g.polyCount = s.polyCount;
					g.area = version == 2 ? s.area : 1;
					Widen3( g.mins, s.mins );
					Widen3( g.maxs, s.maxs );
				}
				std::int32_t np = 0, ni = 0;
				if ( !r.Get( np ) || !r.GetVec( m.occlusion.polys, np ) || !r.Get( ni ) || !r.GetVec( m.occlusion.vertexIndices, ni ) || r.pos != r.size )
					return Fail( error, "OCCLUSION: polys and indices don't parse" );
				return true;
			}
			case LeafsLump:
			{
				if ( !d.empty() && m.stock[lump].version != 1 )
					return Fail( error, "LEAFS version %d: only version 1 leafs widen", m.stock[lump].version );
				std::vector<stock::Leaf> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.leafs.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
				{
					Leaf &g = m.leafs[i];
					g = {};
					g.contents = s[i].contents;
					g.cluster = s[i].cluster;
					int area = s[i].areaFlags & 0x1FF;
					g.area = (std::int16_t)( area >= 0x100 ? area - 0x200 : area );
					g.flags = (std::int16_t)( s[i].areaFlags >> 9 );
					Widen3( g.mins, s[i].mins );
					Widen3( g.maxs, s[i].maxs );
					g.firstleafface = s[i].firstleafface;
					g.numleaffaces = s[i].numleaffaces;
					g.firstleafbrush = s[i].firstleafbrush;
					g.numleafbrushes = s[i].numleafbrushes;
					g.leafWaterDataID = s[i].leafWaterDataID;
				}
				return true;
			}
			case EdgesLump:
			{
				std::vector<stock::Edge> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.edges.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
					m.edges[i] = { { s[i].v[0], s[i].v[1] } };
				return true;
			}
			case ModelsLump:
			{
				std::vector<stock::Model> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.models.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
				{
					Model &g = m.models[i];
					g = {};
					Widen3( g.mins, s[i].mins );
					Widen3( g.maxs, s[i].maxs );
					Widen3( g.origin, s[i].origin );
					g.headnode = s[i].headnode;
					g.firstface = s[i].firstface;
					g.numfaces = s[i].numfaces;
				}
				return true;
			}
			case WorldLightsLump: return WidenWorldLights( m.stock[lump], m.worldLights, lump, error );
			case WorldLightsHdrLump: return WidenWorldLights( m.stock[lump], m.worldLightsHdr, lump, error );
			case LeafFacesLump:
			case LeafBrushesLump:
			case VertNormalIndicesLump:
			case PrimIndicesLump:
			{
				std::vector<std::uint16_t> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				std::vector<std::uint32_t> &out = lump == LeafFacesLump ? m.leafFaces : lump == LeafBrushesLump ? m.leafBrushes :
					lump == VertNormalIndicesLump ? m.vertNormalIndices : m.primIndices;
				out.assign( s.begin(), s.end() );
				return true;
			}
			case BrushSidesLump:
			{
				std::vector<stock::BrushSide> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.brushSides.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
					m.brushSides[i] = { s[i].planenum, s[i].texinfo, s[i].dispinfo, s[i].bevel, s[i].thin };
				return true;
			}
			case AreaPortalsLump:
			{
				std::vector<stock::AreaPortal> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.areaPortals.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
					m.areaPortals[i] = { s[i].portalKey, s[i].otherArea, s[i].firstClipPortalVert, s[i].numClipPortalVerts, s[i].planenum };
				return true;
			}
			case DispInfoLump:
			{
				std::vector<stock::DispInfo> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.dispInfo.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
				{
					DispInfo &g = m.dispInfo[i];
					g = {};
					Widen3( g.startPosition, s[i].startPosition );
					g.dispVertStart = s[i].dispVertStart;
					g.dispTriStart = s[i].dispTriStart;
					g.power = s[i].power;
					g.minTess = s[i].minTess;
					g.smoothingAngle = s[i].smoothingAngle;
					g.contents = s[i].contents;
					g.mapFace = s[i].mapFace;
					g.lightmapAlphaStart = s[i].lightmapAlphaStart;
					g.lightmapSamplePositionStart = s[i].lightmapSamplePositionStart;
					for ( int e = 0; e < 4; e++ )
						for ( int k = 0; k < 2; k++ )
						{
							const stock::DispSub &ss = s[i].edges[e][k];
							g.edgeNeighbors[e].subNeighbors[k] = { WidenNeighbor( ss.neighbor ), ss.orientation, ss.span, ss.neighborSpan, 0 };
						}
					for ( int c = 0; c < 4; c++ )
					{
						for ( int k = 0; k < 4; k++ )
							g.cornerNeighbors[c].neighbors[k] = WidenNeighbor( s[i].corners[c].neighbors[k] );
						g.cornerNeighbors[c].count = s[i].corners[c].count;
					}
					CopyArray( g.allowedVerts, s[i].allowedVerts, AllowedVertsWords );
				}
				return true;
			}
			case LeafAmbientIndexLump:
			case LeafAmbientIndexHdrLump:
				// with the samples
				return true;
			case LeafAmbientLightingLump:
				return WidenAmbient( m.stock[lump], m.stock[LeafAmbientIndexLump], m.leafs, m.leafAmbientIndex, m.leafAmbientLighting, lump,
					options.skipUnwidened, error );
			case LeafAmbientLightingHdrLump:
				return WidenAmbient( m.stock[lump], m.stock[LeafAmbientIndexHdrLump], m.leafs, m.leafAmbientIndexHdr, m.leafAmbientLightingHdr, lump,
					options.skipUnwidened, error );
			case LeafWaterDataLump:
			{
				std::vector<stock::LeafWaterData> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.leafWaterData.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
					m.leafWaterData[i] = { s[i].surfaceZ, s[i].minZ, s[i].surfaceTexInfoID, 0 };
				return true;
			}
			case PrimitivesLump:
			{
				std::vector<stock::Primitive> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.primitives.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
					m.primitives[i] = { s[i].type, { 0, 0, 0 }, s[i].firstIndex, s[i].indexCount, s[i].firstVert, s[i].vertCount };
				return true;
			}
			case CubemapsLump:
			{
				std::vector<stock::Cubemap> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.cubemaps.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
				{
					m.cubemaps[i] = {};
					Widen3( m.cubemaps[i].origin, s[i].origin );
					m.cubemaps[i].size = s[i].size;
				}
				return true;
			}
			case OverlaysLump:
			{
				std::vector<stock::Overlay<64>> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.overlays.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
					WidenOverlay( s[i], m.overlays[i] );
				return true;
			}
			case WaterOverlaysLump:
			{
				std::vector<stock::Overlay<256>> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.waterOverlays.resize( s.size() );
				for ( std::size_t i = 0; i < s.size(); i++ )
					WidenOverlay( s[i], m.waterOverlays[i] );
				return true;
			}
			case LeafMinDistToWaterLump:
			{
				std::vector<std::uint16_t> s;
				if ( !StockRecords( d, s, lump, error ) ) return false;
				m.leafMinDistToWater.assign( s.begin(), s.end() );
				return true;
			}
			case PhysCollideLump:
			{
				Reader r( d );
				while ( r.pos < r.size )
				{
					stock::PhysModel pm;
					if ( !r.Get( pm ) )
						return Fail( error, "PHYSCOLLIDE: truncated model header" );
					if ( pm.modelIndex == -1 )
						break;
					CollideModelData cm;
					cm.modelIndex = pm.modelIndex;
					cm.pieces.resize( 1 );
					cm.pieces[0].solidCount = pm.solidCount;
					if ( pm.dataSize < 0 || pm.keydataSize < 0 || !r.GetVec( cm.pieces[0].data, pm.dataSize ) || !r.GetVec( cm.pieces[0].keydata, pm.keydataSize ) )
						return Fail( error, "PHYSCOLLIDE: model %d runs past the lump", pm.modelIndex );
					m.physCollide.push_back( std::move( cm ) );
				}
				return true;
			}
			}
			return Fail( error, "%s: no widening", LumpName( lump ) );
		}

		// Stock game lumps: absolute file offsets
		bool WidenStockGameLumps( Map &m, const std::uint8_t *file, std::size_t fileSize, const LoadOptions &options, std::string *error )
		{
			const Bytes &d = m.stock[GameLump].data;
			if ( d.empty() )
				return true;
			Reader r( d );
			std::int32_t count = 0;
			std::vector<stock::GameLump> dir;
			if ( !r.Get( count ) || !r.GetVec( dir, count ) )
				return Fail( error, "GAME_LUMP: directory doesn't fit" );
			for ( const stock::GameLump &e : dir )
			{
				// compressed game lumps end with an empty entry marking the last one's end
				if ( e.id == 0 && e.filelen == 0 )
					continue;
				GameLumpData g;
				g.id = e.id;
				g.flags = (std::uint16_t)( e.flags & ~1 );
				g.version = e.version;
				Bytes payload;
				if ( !ReadGamePayload( file, fileSize, e.fileofs, e.filelen, ( e.flags & 1 ) != 0, payload, error ) )
					return false;
				if ( g.id == StaticPropsId && g.version >= 4 && g.version <= 7 )
				{
					// HL2's versions: 56 bytes a prop in v4, then forced fade scale (v5), DX levels (v6) and a diffuse
					// modulation (v7) on the end. Flags are a byte after solid
					const std::size_t size = 56 + ( g.version >= 5 ? 4 : 0 ) + ( g.version >= 6 ? 4 : 0 ) + ( g.version >= 7 ? 4 : 0 );
					Reader p( payload );
					std::int32_t n = 0, nl = 0, np = 0;
					std::vector<std::uint16_t> leaves;
					StaticPropsData &sp = m.staticProps;
					if ( !p.Get( n ) || !p.GetVec( sp.names, n ) || !p.Get( nl ) || !p.GetVec( leaves, nl ) || !p.Get( np ) || np < 0 ||
						(std::uint64_t)np * size != p.size - p.pos )
						return Fail( error, "sprp v%d: doesn't parse", g.version );
					sp.leaves.assign( leaves.begin(), leaves.end() );
					sp.props.resize( (std::size_t)np );
					for ( std::size_t i = 0; i < sp.props.size(); i++ )
					{
						const std::uint8_t *in = p.p + p.pos + i * size;
						auto get = [&]( std::size_t at, auto &out ) { memcpy( &out, in + at, sizeof( out ) ); };
						StaticProp &o = sp.props[i];
						o = {};
						float origin[3], lighting[3];
						std::uint16_t propType, firstLeaf, leafCount;
						std::uint8_t flags;
						get( 0, origin );
						get( 12, o.angles );
						get( 24, propType );
						get( 26, firstLeaf );
						get( 28, leafCount );
						get( 30, o.solid );
						get( 31, flags );
						get( 32, o.skin );
						get( 36, o.fadeMinDist );
						get( 40, o.fadeMaxDist );
						get( 44, lighting );
						Widen3( o.origin, origin );
						Widen3( o.lightingOrigin, lighting );
						o.propType = propType;
						o.firstLeaf = firstLeaf;
						o.leafCount = leafCount;
						o.flags = flags;
						o.forcedFadeScale = 1.0f;
						if ( g.version >= 5 )
							get( 56, o.forcedFadeScale );
						if ( g.version >= 6 )
						{
							get( 60, o.minDXLevel );
							get( 62, o.maxDXLevel );
						}
						memset( o.diffuseModulation, 255, 4 );
						if ( g.version >= 7 )
							get( 64, o.diffuseModulation );
						o.uniformScale = 1.0f;
					}
					g.version = StaticPropsVersion;
				}
				else if ( g.id == StaticPropsId )
				{
					if ( g.version != 10 )
					{
						if ( options.skipUnwidened )
							continue;
						return Fail( error, "sprp version %d: only versions 4 to 7 and GMod's 10 widen", g.version );
					}
					Reader p( payload );
					std::int32_t n = 0, nl = 0, np = 0;
					std::vector<std::uint16_t> leaves;
					std::vector<stock::StaticProp10> props;
					StaticPropsData &sp = m.staticProps;
					if ( !p.Get( n ) || !p.GetVec( sp.names, n ) || !p.Get( nl ) || !p.GetVec( leaves, nl ) || !p.Get( np ) || !p.GetVec( props, np ) || p.pos != p.size )
						return Fail( error, "sprp v10: doesn't parse" );
					sp.leaves.assign( leaves.begin(), leaves.end() );
					sp.props.resize( props.size() );
					for ( std::size_t i = 0; i < props.size(); i++ )
					{
						const stock::StaticProp10 &s = props[i];
						StaticProp &o = sp.props[i];
						o = {};
						Widen3( o.origin, s.origin );
						CopyArray( o.angles, s.angles, 3 );
						o.propType = s.propType;
						o.firstLeaf = s.firstLeaf;
						o.leafCount = s.leafCount;
						o.solid = s.solid;
						o.skin = s.skin;
						o.fadeMinDist = s.fadeMinDist;
						o.fadeMaxDist = s.fadeMaxDist;
						Widen3( o.lightingOrigin, s.lightingOrigin );
						o.forcedFadeScale = s.forcedFadeScale;
						o.minDXLevel = s.minDXLevel;
						o.maxDXLevel = s.maxDXLevel;
						o.flags = s.flags;
						o.lightmapResolutionX = s.lightmapResolutionX;
						o.lightmapResolutionY = s.lightmapResolutionY;
						memset( o.diffuseModulation, 255, 4 );
						o.uniformScale = 1.0f;
					}
					g.version = StaticPropsVersion;
				}
				else if ( g.id == DetailPropsId && !payload.empty() )
				{
					if ( g.version != 4 )
					{
						if ( options.skipUnwidened )
							continue;
						return Fail( error, "dprp version %d: only version 4 widens", g.version );
					}
					Reader p( payload );
					std::int32_t nm = 0, ns = 0, np = 0;
					std::vector<stock::DetailProp> props;
					DetailPropsData &dp = m.detailProps;
					if ( !p.Get( nm ) || !p.GetVec( dp.models, nm ) || !p.Get( ns ) || !p.GetVec( dp.sprites, ns ) || !p.Get( np ) || !p.GetVec( props, np ) || p.pos != p.size )
						return Fail( error, "dprp v4: doesn't parse" );
					dp.props.resize( props.size() );
					for ( std::size_t i = 0; i < props.size(); i++ )
					{
						const stock::DetailProp &s = props[i];
						DetailProp &o = dp.props[i];
						o = {};
						Widen3( o.origin, s.origin );
						CopyArray( o.angles, s.angles, 3 );
						o.detailModel = s.detailModel;
						o.leaf = s.leaf;
						CopyArray( o.lighting, s.lighting, 4 );
						o.lightStyles = s.lightStyles;
						o.lightStyleCount = s.lightStyleCount;
						o.swayAmount = s.swayAmount;
						o.shapeAngle = s.shapeAngle;
						o.shapeSize = s.shapeSize;
						o.orientation = s.orientation;
						o.type = s.type;
						o.scale = s.scale;
					}
					g.version = DetailPropsVersion;
				}
				else if ( g.id == DetailPropsId )
				{
					g.version = DetailPropsVersion;
				}
				else
				{
					g.data = std::move( payload );
				}
				m.gameLumps.push_back( std::move( g ) );
			}
			return true;
		}

		bool LoadStock( const std::uint8_t *f, std::size_t size, Map &m, const LoadOptions &options, std::string *error )
		{
			if ( size < StockHeaderSize )
				return Fail( error, "file too small for a BSP header" );
			std::int32_t version;
			memcpy( &version, f + 4, 4 );
			if ( version < 19 || version > 21 )
				return Fail( error, "BSP version %d: GMod loads 19 to 21", version );
			StockLump lumps[StockLumps];
			memcpy( lumps, f + 8, sizeof( lumps ) );
			if ( lumps[0].version > 1000 )
				return Fail( error, "L4D2 ordered lump headers aren't supported" );
			m.loadedGmx = false;
			m.stockBspVersion = version;
			memcpy( &m.mapRevision, f + 0x408, 4 );
			for ( int i = 0; i < StockLumps; i++ )
			{
				const StockLump &l = lumps[i];
				if ( l.length < 0 || l.offset < 0 || (std::uint64_t)l.offset + (std::uint64_t)l.length > size )
					return Fail( error, "%s runs past the file", LumpName( i ) );
				RawLump &r = m.stock[i];
				r.version = l.version;
				if ( i == GameLump )
					r.data.assign( f + l.offset, f + l.offset + l.length );
				else if ( !Unpack( f + l.offset, (std::size_t)l.length, r.data, r.compressed, LumpName( i ), error ) )
					return false;
			}
			if ( !m.stock[63].data.empty() )
				return Fail( error, "DISP_MULTIBLEND (lump 63) isn't supported" );
			// leafs first: the ambient samples are fractions of their boxes
			if ( !WidenStockLump( m, LeafsLump, options, error ) )
				return false;
			for ( int i = 0; i < StockLumps; i++ )
			{
				if ( !IsChangedLump( i ) )
					continue;
				m.stockVersions[i] = m.stock[i].version;
				if ( i == GameLump || i == LeafsLump )
					continue;
				if ( !WidenStockLump( m, i, options, error ) )
					return false;
			}
			if ( !WidenStockGameLumps( m, f, size, options, error ) )
				return false;
			for ( int i = 0; i < StockLumps; i++ )
			{
				if ( IsChangedLump( i ) )
				{
					m.stock[i].data.clear();
					m.stock[i].version = 0;
				}
			}
			m.stock[GameLump].compressed = false;
			// GMX treats the world's brushes as the map
			if ( !m.models.empty() )
			{
				CopyArray( m.coreMins, m.models[0].mins, 3 );
				CopyArray( m.coreMaxs, m.models[0].maxs, 3 );
			}
			return true;
		}

		bool LoadGmx( const std::uint8_t *f, std::size_t size, Map &m, std::string *error )
		{
			if ( size < sizeof( Header ) )
				return Fail( error, "file is %zu bytes, smaller than the GMX header", size );
			Header h;
			memcpy( &h, f, sizeof( h ) );
			if ( h.gmxVersion != Revision )
				return Fail( error, "gmxVersion %d: this reads revision %d", h.gmxVersion, Revision );
			if ( h.gmxHeaderSize != GmxHeaderSize )
				return Fail( error, "gmxHeaderSize %d, not %d", h.gmxHeaderSize, GmxHeaderSize );
			m.loadedGmx = true;
			m.mapRevision = h.mapRevision;
			m.gmxVersion = h.gmxVersion;
			m.flags = h.flags;
			CopyArray( m.coreMins, h.coreMins, 3 );
			CopyArray( m.coreMaxs, h.coreMaxs, 3 );

			int holder[StockLumps];
			for ( int i = 0; i < StockLumps; i++ )
				holder[i] = -1;
			bool standIn[GmxLumps] = {};
			for ( int j = 0; j < GmxLumps; j++ )
			{
				const GmxLump &g = h.gmxLumps[j];
				if ( j != LightingLayersLump && g.length > 0 && g.replaces >= 0 && g.replaces < StockLumps && holder[g.replaces] < 0 )
				{
					holder[g.replaces] = j;
					standIn[j] = true;
				}
			}

			auto read = [&]( std::int64_t ofs, std::int64_t len, std::int32_t fourCC, Bytes &out, bool &compressed, const char *what ) -> bool
			{
				if ( len <= 0 )
				{
					out.clear();
					compressed = false;
					return true;
				}
				if ( ofs < 0 || (std::uint64_t)ofs > size || (std::uint64_t)len > size - (std::uint64_t)ofs )
					return Fail( error, "%s runs past the file", what );
				if ( !Unpack( f + ofs, (std::size_t)len, out, compressed, what, error ) )
					return false;
				if ( compressed && fourCC && (std::size_t)fourCC != out.size() )
					return Fail( error, "%s: fourCC says %d bytes uncompressed, LZMA gave %zu", what, fourCC, out.size() );
				return true;
			};

			for ( int i = 0; i < StockLumps; i++ )
			{
				std::int64_t ofs, len;
				std::int32_t ver, fourCC;
				if ( holder[i] >= 0 )
				{
					const GmxLump &g = h.gmxLumps[holder[i]];
					ofs = g.offset; len = g.length; ver = g.version; fourCC = g.fourCC;
				}
				else
				{
					const StockLump &s = h.lumps[i];
					ofs = s.offset; len = s.length; ver = s.version; fourCC = s.fourCC;
				}
				Bytes d;
				bool compressed = false;
				if ( !read( ofs, len, fourCC, d, compressed, LumpName( i ) ) )
					return false;
				m.stock[i].compressed = compressed;
				if ( IsChangedLump( i ) )
				{
					if ( !d.empty() && ver != GmxLumpVersion )
						return Fail( error, "%s has data at version %#x, not %#x", LumpName( i ), ver, GmxLumpVersion );
					if ( !ParseChanged( m, i, d, error ) )
						return false;
				}
				else
				{
					m.stock[i].data = std::move( d );
					m.stock[i].version = ver;
				}
			}

			for ( int j = 0; j < GmxLumps; j++ )
			{
				const GmxLump &g = h.gmxLumps[j];
				if ( standIn[j] || g.length <= 0 )
					continue;
				Bytes d;
				bool compressed = false;
				if ( !read( g.offset, g.length, g.fourCC, d, compressed, "GMX lump" ) )
					return false;
				if ( j == LightingLayersLump )
				{
					if ( g.version != GmxLumpVersion )
						return Fail( error, "LIGHTING_LAYERS at version %#x, not %#x", g.version, GmxLumpVersion );
					if ( !ParseLayers( d, m.lightingLayers, error ) )
						return false;
					continue;
				}
				m.gmxLumps[j].data = std::move( d );
				m.gmxLumps[j].version = g.version;
				m.gmxLumps[j].compressed = compressed;
			}
			return true;
		}

		//-----------------------------------------------------------------------------
		// Narrowing to stock lump bytes
		//-----------------------------------------------------------------------------
		void NarrowFace( Narrow &n, const Face &g, stock::Face &s, const char *what, std::size_t i )
		{
			s = {};
			s.planenum = n.Index<std::uint16_t>( g.planenum, what, i, "planenum" );
			s.side = g.side;
			s.onNode = g.onNode;
			s.firstedge = g.firstedge;
			s.numedges = n.Index<std::int16_t>( g.numedges, what, i, "numedges" );
			s.texinfo = n.Index<std::int16_t>( g.texinfo, what, i, "texinfo" );
			s.dispinfo = n.Index<std::int16_t>( g.dispinfo, what, i, "dispinfo" );
			s.surfaceFogVolumeID = n.Index<std::int16_t>( g.surfaceFogVolumeID, what, i, "surfaceFogVolumeID" );
			CopyArray( s.styles, g.styles, 4 );
			s.lightofs = g.lightofs;
			s.area = n.F( g.area, what, i, "area" );
			s.lightmapMins[0] = n.Index<std::int32_t>( g.lightmapMins[0], what, i, "lightmapMins[0]" );
			s.lightmapMins[1] = n.Index<std::int32_t>( g.lightmapMins[1], what, i, "lightmapMins[1]" );
			CopyArray( s.lightmapSize, g.lightmapSize, 2 );
			s.origFace = g.origFace;
			std::uint32_t count = g.numPrims & 0x7FFFFFFFu;
			s.numPrims = (std::uint16_t)( n.Index<std::uint16_t>( count, what, i, "numPrims" ) & 0x7FFF ) | (std::uint16_t)( ( g.numPrims >> 31 ) << 15 );
			if ( count > 0x7FFF )
				n.Index<std::int16_t>( 0x10000, what, i, "numPrims" );
			s.firstPrimID = n.Index<std::uint16_t>( g.firstPrimID, what, i, "firstPrimID" );
			s.smoothingGroups = g.smoothingGroups;
			// the lightmap layer is the lightmap itself. Stock has no visibility layers
			if ( ( g.lightingLayers & ~LightmapLayer ) && !n.lossy )
				n.Bad( what, i, "lightingLayers", "has visibility layers stock can't hold", g.lightingLayers );
		}

		template <class S> void PutStock( Bytes &b, const std::vector<S> &v )
		{
			PutVec( b, v );
		}

		void NarrowWorldLights( Narrow &n, const std::vector<WorldLight> &v, int version, Bytes &b, const char *what )
		{
			for ( std::size_t i = 0; i < v.size(); i++ )
			{
				const WorldLight &g = v[i];
				stock::WorldLightTail t = { g.cluster, g.type, g.style, g.stopdot, g.stopdot2, g.exponent, g.radius, g.constantAttn,
					g.linearAttn, g.quadraticAttn, g.flags, g.texinfo, g.owner };
				if ( g.lightMode != BakedLight && !n.lossy )
					n.Bad( what, i, "lightMode", "isn't baked: stock has no light modes", g.lightMode );
				if ( version == 1 )
				{
					stock::WorldLight1 s = {};
					n.F3( s.origin, g.origin, what, i, "origin" );
					CopyArray( s.intensity, g.intensity, 3 );
					CopyArray( s.normal, g.normal, 3 );
					CopyArray( s.shadowCastOffset, g.shadowCastOffset, 3 );
					s.t = t;
					Put( b, s );
				}
				else
				{
					stock::WorldLight0 s = {};
					n.F3( s.origin, g.origin, what, i, "origin" );
					CopyArray( s.intensity, g.intensity, 3 );
					CopyArray( s.normal, g.normal, 3 );
					s.t = t;
					if ( ( g.shadowCastOffset[0] || g.shadowCastOffset[1] || g.shadowCastOffset[2] ) && !n.lossy )
						n.Bad( what, i, "shadowCastOffset", "is set, and version 0 has none", g.shadowCastOffset[0] );
					Put( b, s );
				}
			}
		}

		int WorldLightsVersion( const Map &m, const std::vector<WorldLight> &v, int lump )
		{
			if ( m.stockVersions[lump] == 0 || m.stockVersions[lump] == 1 )
				return m.stockVersions[lump];
			for ( const WorldLight &l : v )
				if ( l.shadowCastOffset[0] || l.shadowCastOffset[1] || l.shadowCastOffset[2] )
					return 1;
			// GMod's vrad writes version 1
			return 1;
		}

		template <int N, class G> void NarrowOverlay( Narrow &n, const G &g, stock::Overlay<N> &s, const char *what, std::size_t i )
		{
			s = {};
			s.id = g.id;
			s.texInfo = n.Index<std::int16_t>( g.texInfo, what, i, "texInfo" );
			s.faceCountAndRenderOrder = n.Index<std::uint16_t>( g.faceCountAndRenderOrder, what, i, "faceCountAndRenderOrder" );
			CopyArray( s.faces, g.faces, N );
			CopyArray( s.u, g.u, 2 );
			CopyArray( s.v, g.v, 2 );
			for ( int k = 0; k < 4; k++ )
				CopyArray( s.uvPoints[k], g.uvPoints[k], 3 );
			n.F3( s.origin, g.origin, what, i, "origin" );
			CopyArray( s.basisNormal, g.basisNormal, 3 );
		}

		bool NarrowAmbient( Narrow &n, const std::vector<LeafAmbientLighting> &v, const std::vector<LeafAmbientIndex> &idx, const std::vector<Leaf> &leafs,
			Bytes &b, const char *what )
		{
			std::size_t k = 0;
			for ( std::size_t leaf = 0; leaf < idx.size() && leaf < leafs.size(); leaf++ )
			{
				for ( std::uint32_t c = 0; c < idx[leaf].ambientSampleCount; c++, k++ )
				{
					if ( k >= v.size() )
						return Fail( n.error, "%s: index counts run past the samples", what );
					stock::AmbientLighting s = {};
					CopyArray( s.cube, v[k].cube, 24 );
					std::uint8_t out[3];
					for ( int a = 0; a < 3; a++ )
					{
						double mins = leafs[leaf].mins[a], maxs = leafs[leaf].maxs[a], ext = maxs - mins;
						double f = ext > 0 ? ( v[k].position[a] - mins ) / ext * 255.0 : 0.0;
						double r = std::floor( f + 0.5 );
						r = r < 0 ? 0 : r > 255 ? 255 : r;
						out[a] = (std::uint8_t)r;
						if ( AmbientPosition( out[a], mins, maxs ) != v[k].position[a] && !n.lossy )
							n.Bad( what, k, "position", "isn't a byte fraction of its leaf's box", v[k].position[a] );
					}
					s.x = out[0];
					s.y = out[1];
					s.z = out[2];
					Put( b, s );
				}
			}
			if ( k != v.size() )
				return Fail( n.error, "%s: index counts sum to %zu, the lump holds %zu samples", what, k, v.size() );
			return true;
		}

		// A changed lump's stock bytes and version
		bool NarrowLump( Narrow &n, const Map &m, int lump, Bytes &b, std::int32_t &version )
		{
			const char *what = LumpName( lump );
			version = 0;
			switch ( lump )
			{
			case PlanesLump:
				for ( std::size_t i = 0; i < m.planes.size(); i++ )
				{
					stock::Plane s = {};
					n.F3( s.normal, m.planes[i].normal, what, i, "normal" );
					s.dist = n.F( m.planes[i].dist, what, i, "dist" );
					s.type = m.planes[i].type;
					Put( b, s );
				}
				return true;
			case VertexesLump:
			case PrimVertsLump:
			case ClipPortalVertsLump:
			{
				const std::vector<Vertex> &v = lump == VertexesLump ? m.vertexes : lump == PrimVertsLump ? m.primVerts : m.clipPortalVerts;
				for ( std::size_t i = 0; i < v.size(); i++ )
				{
					stock::Vertex s;
					n.F3( s.point, v[i].point, what, i, "point" );
					Put( b, s );
				}
				return true;
			}
			case NodesLump:
				for ( std::size_t i = 0; i < m.nodes.size(); i++ )
				{
					const Node &g = m.nodes[i];
					stock::Node s = {};
					s.planenum = g.planenum;
					CopyArray( s.children, g.children, 2 );
					for ( int k = 0; k < 3; k++ )
					{
						s.mins[k] = n.I<std::int16_t>( g.mins[k], what, i, "mins" );
						s.maxs[k] = n.I<std::int16_t>( g.maxs[k], what, i, "maxs" );
					}
					s.firstface = n.Index<std::uint16_t>( g.firstface, what, i, "firstface" );
					s.numfaces = n.Index<std::uint16_t>( g.numfaces, what, i, "numfaces" );
					s.area = n.Index<std::int16_t>( g.area, what, i, "area" );
					Put( b, s );
				}
				return true;
			case TexInfoLump:
				for ( std::size_t i = 0; i < m.texinfo.size(); i++ )
				{
					stock::TexInfo s = {};
					for ( int j = 0; j < 2; j++ )
						for ( int k = 0; k < 4; k++ )
						{
							s.textureVecs[j][k] = n.F( m.texinfo[i].textureVecs[j][k], what, i, "textureVecs" );
							s.lightmapVecs[j][k] = n.F( m.texinfo[i].lightmapVecs[j][k], what, i, "lightmapVecs" );
						}
					s.flags = m.texinfo[i].flags;
					s.texdata = m.texinfo[i].texdata;
					Put( b, s );
				}
				return true;
			case FacesLump:
			case OriginalFacesLump:
			case FacesHdrLump:
			{
				const std::vector<Face> &v = lump == FacesLump ? m.faces : lump == OriginalFacesLump ? m.origFaces : m.facesHdr;
				version = 1;
				for ( std::size_t i = 0; i < v.size(); i++ )
				{
					stock::Face s;
					NarrowFace( n, v[i], s, what, i );
					Put( b, s );
				}
				return true;
			}
			case OcclusionLump:
			{
				const OcclusionData &o = m.occlusion;
				version = 2;
				Put( b, (std::int32_t)o.occluders.size() );
				for ( std::size_t i = 0; i < o.occluders.size(); i++ )
				{
					const Occluder &g = o.occluders[i];
					stock::Occluder2 s = {};
					s.flags = g.flags;
					s.firstPoly = g.firstPoly;
					s.polyCount = g.polyCount;
					n.F3( s.mins, g.mins, what, i, "mins" );
					n.F3( s.maxs, g.maxs, what, i, "maxs" );
					s.area = g.area;
					Put( b, s );
				}
				Put( b, (std::int32_t)o.polys.size() );
				PutVec( b, o.polys );
				Put( b, (std::int32_t)o.vertexIndices.size() );
				PutVec( b, o.vertexIndices );
				return true;
			}
			case LeafsLump:
				version = 1;
				for ( std::size_t i = 0; i < m.leafs.size(); i++ )
				{
					const Leaf &g = m.leafs[i];
					stock::Leaf s = {};
					s.contents = g.contents;
					s.cluster = n.Index<std::int16_t>( g.cluster, what, i, "cluster" );
					if ( g.area < -256 || g.area > 255 )
						n.Index<std::int8_t>( 1000, what, i, "area" );
					if ( g.flags < 0 || g.flags > 127 )
						n.Index<std::int8_t>( 1000, what, i, "flags" );
					s.areaFlags = (std::uint16_t)( ( g.area & 0x1FF ) | ( ( g.flags & 0x7F ) << 9 ) );
					for ( int k = 0; k < 3; k++ )
					{
						s.mins[k] = n.I<std::int16_t>( g.mins[k], what, i, "mins" );
						s.maxs[k] = n.I<std::int16_t>( g.maxs[k], what, i, "maxs" );
					}
					s.firstleafface = n.Index<std::uint16_t>( g.firstleafface, what, i, "firstleafface" );
					s.numleaffaces = n.Index<std::uint16_t>( g.numleaffaces, what, i, "numleaffaces" );
					s.firstleafbrush = n.Index<std::uint16_t>( g.firstleafbrush, what, i, "firstleafbrush" );
					s.numleafbrushes = n.Index<std::uint16_t>( g.numleafbrushes, what, i, "numleafbrushes" );
					s.leafWaterDataID = n.Index<std::int16_t>( g.leafWaterDataID, what, i, "leafWaterDataID" );
					Put( b, s );
				}
				return true;
			case EdgesLump:
				for ( std::size_t i = 0; i < m.edges.size(); i++ )
				{
					stock::Edge s = { { n.Index<std::uint16_t>( m.edges[i].v[0], what, i, "v[0]" ), n.Index<std::uint16_t>( m.edges[i].v[1], what, i, "v[1]" ) } };
					Put( b, s );
				}
				return true;
			case ModelsLump:
				for ( std::size_t i = 0; i < m.models.size(); i++ )
				{
					const Model &g = m.models[i];
					stock::Model s = {};
					n.F3( s.mins, g.mins, what, i, "mins" );
					n.F3( s.maxs, g.maxs, what, i, "maxs" );
					n.F3( s.origin, g.origin, what, i, "origin" );
					s.headnode = g.headnode;
					s.firstface = g.firstface;
					s.numfaces = g.numfaces;
					Put( b, s );
				}
				return true;
			case WorldLightsLump:
			case WorldLightsHdrLump:
			{
				const std::vector<WorldLight> &v = lump == WorldLightsLump ? m.worldLights : m.worldLightsHdr;
				version = WorldLightsVersion( m, v, lump );
				NarrowWorldLights( n, v, version, b, what );
				return true;
			}
			case LeafFacesLump:
			case LeafBrushesLump:
			case VertNormalIndicesLump:
			case PrimIndicesLump:
			{
				const std::vector<std::uint32_t> &v = lump == LeafFacesLump ? m.leafFaces : lump == LeafBrushesLump ? m.leafBrushes :
					lump == VertNormalIndicesLump ? m.vertNormalIndices : m.primIndices;
				for ( std::size_t i = 0; i < v.size(); i++ )
					Put( b, n.Index<std::uint16_t>( v[i], what, i, "index" ) );
				return true;
			}
			case BrushSidesLump:
				for ( std::size_t i = 0; i < m.brushSides.size(); i++ )
				{
					const BrushSide &g = m.brushSides[i];
					stock::BrushSide s = { n.Index<std::uint16_t>( g.planenum, what, i, "planenum" ), n.Index<std::int16_t>( g.texinfo, what, i, "texinfo" ),
						n.Index<std::int16_t>( g.dispinfo, what, i, "dispinfo" ), n.Index<std::uint8_t>( g.bevel, what, i, "bevel" ),
						n.Index<std::uint8_t>( g.thin, what, i, "thin" ) };
					Put( b, s );
				}
				return true;
			case AreaPortalsLump:
				for ( std::size_t i = 0; i < m.areaPortals.size(); i++ )
				{
					const AreaPortal &g = m.areaPortals[i];
					stock::AreaPortal s = { n.Index<std::uint16_t>( g.portalKey, what, i, "portalKey" ), n.Index<std::uint16_t>( g.otherArea, what, i, "otherArea" ),
						n.Index<std::uint16_t>( g.firstClipPortalVert, what, i, "firstClipPortalVert" ),
						n.Index<std::uint16_t>( g.numClipPortalVerts, what, i, "numClipPortalVerts" ), g.planenum };
					Put( b, s );
				}
				return true;
			case DispInfoLump:
				for ( std::size_t i = 0; i < m.dispInfo.size(); i++ )
				{
					const DispInfo &g = m.dispInfo[i];
					stock::DispInfo s = {};
					n.F3( s.startPosition, g.startPosition, what, i, "startPosition" );
					s.dispVertStart = g.dispVertStart;
					s.dispTriStart = g.dispTriStart;
					s.power = g.power;
					s.minTess = g.minTess;
					s.smoothingAngle = g.smoothingAngle;
					s.contents = g.contents;
					s.mapFace = n.Index<std::uint16_t>( g.mapFace, what, i, "mapFace" );
					s.lightmapAlphaStart = g.lightmapAlphaStart;
					s.lightmapSamplePositionStart = g.lightmapSamplePositionStart;
					for ( int e = 0; e < 4; e++ )
						for ( int k = 0; k < 2; k++ )
						{
							const DispSubNeighbor &gs = g.edgeNeighbors[e].subNeighbors[k];
							stock::DispSub &ss = s.edges[e][k];
							ss.neighbor = gs.neighbor == -1 ? 0xFFFF : n.Index<std::uint16_t>( gs.neighbor, what, i, "edgeNeighbor" );
							ss.orientation = gs.neighborOrientation;
							ss.span = gs.span;
							ss.neighborSpan = gs.neighborSpan;
						}
					for ( int c = 0; c < 4; c++ )
					{
						for ( int k = 0; k < 4; k++ )
						{
							std::int32_t v = g.cornerNeighbors[c].neighbors[k];
							s.corners[c].neighbors[k] = v == -1 ? 0xFFFF : n.Index<std::uint16_t>( v, what, i, "cornerNeighbor" );
						}
						s.corners[c].count = n.Index<std::uint8_t>( g.cornerNeighbors[c].count, what, i, "cornerCount" );
					}
					CopyArray( s.allowedVerts, g.allowedVerts, AllowedVertsWords );
					Put( b, s );
				}
				return true;
			case LeafAmbientIndexLump:
			case LeafAmbientIndexHdrLump:
			{
				const std::vector<LeafAmbientIndex> &v = lump == LeafAmbientIndexLump ? m.leafAmbientIndex : m.leafAmbientIndexHdr;
				for ( std::size_t i = 0; i < v.size(); i++ )
				{
					stock::AmbientIndex s = { n.Index<std::uint16_t>( v[i].ambientSampleCount, what, i, "count" ), n.Index<std::uint16_t>( v[i].firstAmbientSample, what, i, "first" ) };
					Put( b, s );
				}
				return true;
			}
			case LeafAmbientLightingLump:
			case LeafAmbientLightingHdrLump:
			{
				bool ldr = lump == LeafAmbientLightingLump;
				const std::vector<LeafAmbientLighting> &v = ldr ? m.leafAmbientLighting : m.leafAmbientLightingHdr;
				if ( v.empty() )
					return true;
				version = 1;
				return NarrowAmbient( n, v, ldr ? m.leafAmbientIndex : m.leafAmbientIndexHdr, m.leafs, b, what );
			}
			case LeafWaterDataLump:
				for ( std::size_t i = 0; i < m.leafWaterData.size(); i++ )
				{
					const LeafWaterData &g = m.leafWaterData[i];
					stock::LeafWaterData s = { n.F( g.surfaceZ, what, i, "surfaceZ" ), n.F( g.minZ, what, i, "minZ" ),
						n.Index<std::int16_t>( g.surfaceTexInfoID, what, i, "surfaceTexInfoID" ), 0 };
					Put( b, s );
				}
				return true;
			case PrimitivesLump:
				for ( std::size_t i = 0; i < m.primitives.size(); i++ )
				{
					const Primitive &g = m.primitives[i];
					stock::Primitive s = { g.type, 0, n.Index<std::uint16_t>( g.firstIndex, what, i, "firstIndex" ), n.Index<std::uint16_t>( g.indexCount, what, i, "indexCount" ),
						n.Index<std::uint16_t>( g.firstVert, what, i, "firstVert" ), n.Index<std::uint16_t>( g.vertCount, what, i, "vertCount" ) };
					Put( b, s );
				}
				return true;
			case CubemapsLump:
				for ( std::size_t i = 0; i < m.cubemaps.size(); i++ )
				{
					stock::Cubemap s = {};
					for ( int k = 0; k < 3; k++ )
						s.origin[k] = n.I<std::int32_t>( m.cubemaps[i].origin[k], what, i, "origin" );
					s.size = m.cubemaps[i].size;
					Put( b, s );
				}
				return true;
			case OverlaysLump:
				for ( std::size_t i = 0; i < m.overlays.size(); i++ )
				{
					stock::Overlay<64> s;
					NarrowOverlay( n, m.overlays[i], s, what, i );
					Put( b, s );
				}
				return true;
			case WaterOverlaysLump:
				for ( std::size_t i = 0; i < m.waterOverlays.size(); i++ )
				{
					stock::Overlay<256> s;
					NarrowOverlay( n, m.waterOverlays[i], s, what, i );
					Put( b, s );
				}
				return true;
			case LeafMinDistToWaterLump:
				for ( std::size_t i = 0; i < m.leafMinDistToWater.size(); i++ )
					Put( b, n.I<std::uint16_t>( m.leafMinDistToWater[i], what, i, "dist" ) );
				return true;
			case PhysCollideLump:
			{
				if ( m.physCollide.empty() )
					return true;
				for ( std::size_t i = 0; i < m.physCollide.size(); i++ )
				{
					const CollideModelData &c = m.physCollide[i];
					if ( c.pieces.empty() )
						continue;
					if ( c.pieces.size() != 1 && !n.lossy )
						n.Bad( what, i, "pieces", "is more than stock's single collide", (double)c.pieces.size() );
					const CollidePieceData &p = c.pieces[0];
					if ( ( p.origin[0] || p.origin[1] || p.origin[2] ) && !n.lossy )
						n.Bad( what, i, "origin", "isn't zero", p.origin[0] );
					stock::PhysModel pm = { c.modelIndex, (std::int32_t)p.data.size(), (std::int32_t)p.keydata.size(), p.solidCount };
					Put( b, pm );
					PutBytes( b, p.data );
					PutBytes( b, p.keydata );
				}
				stock::PhysModel end = { -1, -1, 0, 0 };
				Put( b, end );
				return true;
			}
			}
			return Fail( n.error, "%s: no narrowing", what );
		}

		// Stock game lump payloads, in order
		bool NarrowGameLumps( Narrow &n, const Map &m, std::vector<GameLumpData> &out )
		{
			for ( const GameLumpData &g : m.gameLumps )
			{
				GameLumpData s = g;
				if ( IsTypedStaticProps( g ) )
				{
					const StaticPropsData &sp = m.staticProps;
					s.version = 10;
					s.data.clear();
					Put( s.data, (std::int32_t)sp.names.size() );
					PutVec( s.data, sp.names );
					Put( s.data, (std::int32_t)sp.leaves.size() );
					for ( std::size_t i = 0; i < sp.leaves.size(); i++ )
						Put( s.data, n.Index<std::uint16_t>( sp.leaves[i], "sprp leaves", i, "leaf" ) );
					Put( s.data, (std::int32_t)sp.props.size() );
					for ( std::size_t i = 0; i < sp.props.size(); i++ )
					{
						const StaticProp &o = sp.props[i];
						stock::StaticProp10 p = {};
						n.F3( p.origin, o.origin, "sprp", i, "origin" );
						CopyArray( p.angles, o.angles, 3 );
						p.propType = n.Index<std::uint16_t>( o.propType, "sprp", i, "propType" );
						p.firstLeaf = n.Index<std::uint16_t>( o.firstLeaf, "sprp", i, "firstLeaf" );
						p.leafCount = n.Index<std::uint16_t>( o.leafCount, "sprp", i, "leafCount" );
						p.solid = o.solid;
						p.skin = o.skin;
						p.fadeMinDist = o.fadeMinDist;
						p.fadeMaxDist = o.fadeMaxDist;
						n.F3( p.lightingOrigin, o.lightingOrigin, "sprp", i, "lightingOrigin" );
						p.forcedFadeScale = o.forcedFadeScale;
						p.minDXLevel = o.minDXLevel;
						p.maxDXLevel = o.maxDXLevel;
						p.flags = o.flags;
						p.lightmapResolutionX = o.lightmapResolutionX;
						p.lightmapResolutionY = o.lightmapResolutionY;
						bool white = o.diffuseModulation[0] == 255 && o.diffuseModulation[1] == 255 && o.diffuseModulation[2] == 255 && o.diffuseModulation[3] == 255;
						if ( ( !white || o.uniformScale != 1.0f ) && !n.lossy )
							n.Bad( "sprp", i, "diffuseModulation/uniformScale", "is set, and v10 has neither", o.uniformScale );
						Put( s.data, p );
					}
				}
				else if ( IsTypedDetailProps( g ) )
				{
					const DetailPropsData &dp = m.detailProps;
					s.version = 4;
					s.data.clear();
					{
						Put( s.data, (std::int32_t)dp.models.size() );
						PutVec( s.data, dp.models );
						Put( s.data, (std::int32_t)dp.sprites.size() );
						PutVec( s.data, dp.sprites );
						Put( s.data, (std::int32_t)dp.props.size() );
						for ( std::size_t i = 0; i < dp.props.size(); i++ )
						{
							const DetailProp &o = dp.props[i];
							stock::DetailProp p = {};
							n.F3( p.origin, o.origin, "dprp", i, "origin" );
							CopyArray( p.angles, o.angles, 3 );
							p.detailModel = n.Index<std::uint16_t>( o.detailModel, "dprp", i, "detailModel" );
							p.leaf = n.Index<std::uint16_t>( o.leaf, "dprp", i, "leaf" );
							CopyArray( p.lighting, o.lighting, 4 );
							p.lightStyles = o.lightStyles;
							p.lightStyleCount = o.lightStyleCount;
							p.swayAmount = o.swayAmount;
							p.shapeAngle = o.shapeAngle;
							p.shapeSize = o.shapeSize;
							p.orientation = o.orientation;
							p.type = o.type;
							p.scale = o.scale;
							Put( s.data, p );
						}
					}
				}
				out.push_back( std::move( s ) );
			}
			return true;
		}

		bool WriteFile( const char *path, const Bytes &b, std::string *error )
		{
			FILE *fp = fopen( path, "wb" );
			if ( !fp )
				return Fail( error, "can't write %s", path );
			std::size_t wrote = b.empty() ? 0 : fwrite( b.data(), 1, b.size(), fp );
			fclose( fp );
			if ( wrote != b.size() )
				return Fail( error, "writing %s failed", path );
			return true;
		}

		bool ReadFile( const char *path, Bytes &b, std::string *error )
		{
			FILE *fp = fopen( path, "rb" );
			if ( !fp )
				return Fail( error, "can't open %s", path );
			_fseeki64( fp, 0, SEEK_END );
			long long size = _ftelli64( fp );
			_fseeki64( fp, 0, SEEK_SET );
			b.resize( size > 0 ? (std::size_t)size : 0 );
			std::size_t got = b.empty() ? 0 : fread( b.data(), 1, b.size(), fp );
			fclose( fp );
			if ( got != b.size() )
				return Fail( error, "reading %s failed", path );
			return true;
		}
	}

	bool IsChangedLump( int lump )
	{
		switch ( lump )
		{
		case PlanesLump: case VertexesLump: case NodesLump: case TexInfoLump: case FacesLump: case OcclusionLump:
		case LeafsLump: case EdgesLump: case ModelsLump: case WorldLightsLump: case LeafFacesLump: case LeafBrushesLump:
		case BrushSidesLump: case AreaPortalsLump: case DispInfoLump: case VertNormalIndicesLump:
		case LeafAmbientIndexHdrLump: case LeafAmbientIndexLump: case OriginalFacesLump: case PhysCollideLump:
		case GameLump: case LeafWaterDataLump: case PrimitivesLump: case PrimVertsLump: case PrimIndicesLump:
		case ClipPortalVertsLump: case CubemapsLump: case OverlaysLump: case LeafMinDistToWaterLump: case WaterOverlaysLump:
		case LeafAmbientLightingHdrLump: case LeafAmbientLightingLump: case WorldLightsHdrLump: case FacesHdrLump:
			return true;
		}
		return false;
	}

	Map::Map()
	{
		for ( int i = 0; i < StockLumps; i++ )
			stockVersions[i] = -1;
	}

	Format Detect( const void *data, std::size_t size )
	{
		if ( size < 8 )
			return Format::Unknown;
		std::int32_t head[2];
		memcpy( head, data, 8 );
		if ( head[0] != Ident )
			return Format::Unknown;
		if ( head[1] == Version )
			return Format::Gmx;
		return Format::Stock;
	}

	Format DetectFile( const char *path )
	{
		FILE *fp = fopen( path, "rb" );
		if ( !fp )
			return Format::Unknown;
		std::uint8_t head[8];
		std::size_t got = fread( head, 1, 8, fp );
		fclose( fp );
		return Detect( head, got );
	}

	bool LoadMemory( const void *data, std::size_t size, Map &map, std::string *error, const LoadOptions &options )
	{
		map = Map();
		const std::uint8_t *f = static_cast<const std::uint8_t *>( data );
		// sizes come from the file: one past what can be had fails the load, not the program
		try
		{
			switch ( Detect( data, size ) )
			{
			case Format::Gmx: return LoadGmx( f, size, map, error );
			case Format::Stock: return LoadStock( f, size, map, options, error );
			default: return Fail( error, "not a VBSP file" );
			}
		}
		catch ( const std::bad_alloc & )
		{
			return Fail( error, "its lumps are bigger than there's memory for" );
		}
		catch ( const std::length_error & )
		{
			return Fail( error, "its lumps are bigger than there's memory for" );
		}
	}

	bool Load( const char *path, Map &map, std::string *error, const LoadOptions &options )
	{
		Bytes b;
		if ( !ReadFile( path, b, error ) )
			return false;
		return LoadMemory( b.data(), b.size(), map, error, options );
	}

	bool WriteMemory( const Map &map, Bytes &out, std::string *error )
	{
		Header h = {};
		h.ident = Ident;
		h.version = Version;
		h.mapRevision = map.mapRevision;
		h.gmxVersion = map.gmxVersion;
		h.gmxHeaderSize = GmxHeaderSize;
		h.flags = map.flags;
		CopyArray( h.coreMins, map.coreMins, 3 );
		CopyArray( h.coreMaxs, map.coreMaxs, 3 );
		for ( int j = 0; j < GmxLumps; j++ )
			h.gmxLumps[j].replaces = -1;

		out.assign( sizeof( Header ), 0 );
		bool usedGmx[GmxLumps] = {};
		usedGmx[LightingLayersLump] = true;
		for ( int j = 0; j < GmxLumps; j++ )
			if ( !map.gmxLumps[j].data.empty() )
				usedGmx[j] = true;

		// stock slots in order, the pakfile last, GMX lumps before it
		int order[StockLumps + GmxLumps];
		int count = 0;
		for ( int i = 0; i < StockLumps; i++ )
			if ( i != PakfileLump )
				order[count++] = i;
		for ( int j = 0; j < GmxLumps; j++ )
			order[count++] = StockLumps + j;
		order[count++] = PakfileLump;

		for ( int k = 0; k < count; k++ )
		{
			int id = order[k];
			bool isGmx = id >= StockLumps;
			int j = id - StockLumps;
			Bytes data;
			std::int32_t version;
			bool compress;
			if ( isGmx )
			{
				if ( j == LightingLayersLump )
				{
					data = SerializeLayers( map.lightingLayers );
					version = GmxLumpVersion;
					compress = false;
				}
				else
				{
					if ( map.gmxLumps[j].data.empty() )
						continue;
					data = map.gmxLumps[j].data;
					version = map.gmxLumps[j].version;
					compress = map.gmxLumps[j].compressed;
				}
			}
			else if ( IsChangedLump( id ) )
			{
				data = SerializeChanged( map, id );
				version = GmxLumpVersion;
				compress = map.stock[id].compressed && id != GameLump;
			}
			else
			{
				data = map.stock[id].data;
				version = map.stock[id].version;
				compress = map.stock[id].compressed;
			}

			std::int32_t fourCC = 0;
			if ( compress && !data.empty() )
			{
				Bytes packed;
				if ( !Compress( data, packed, error ) )
					return false;
				fourCC = (std::int32_t)data.size();
				data = std::move( packed );
			}

			if ( data.empty() )
			{
				if ( isGmx )
					h.gmxLumps[j] = { 0, 0, version, 0, -1, 0 };
				else
					h.lumps[id] = { 0, 0, version, 0 };
				continue;
			}

			std::size_t ofs = AlignUp( out.size(), LumpAlign );
			out.resize( ofs, 0 );
			if ( isGmx )
			{
				h.gmxLumps[j] = { (std::int64_t)ofs, (std::int64_t)data.size(), version, fourCC, -1, 0 };
			}
			else if ( (std::int64_t)( ofs + data.size() ) > StockOffsetLimit )
			{
				int free = -1;
				for ( int g = 1; g < GmxLumps && free < 0; g++ )
					if ( !usedGmx[g] )
						free = g;
				if ( free < 0 )
					return Fail( error, "no free GMX lump entry for %s past 2 GB", LumpName( id ) );
				usedGmx[free] = true;
				h.lumps[id] = { 0, 0, 0, 0 };
				h.gmxLumps[free] = { (std::int64_t)ofs, (std::int64_t)data.size(), version, fourCC, id, 0 };
			}
			else
			{
				h.lumps[id] = { (std::int32_t)ofs, (std::int32_t)data.size(), version, fourCC };
			}
			PutBytes( out, data );
		}
		memcpy( out.data(), &h, sizeof( h ) );
		return true;
	}

	bool Write( const char *path, const Map &map, std::string *error )
	{
		Bytes b;
		if ( !WriteMemory( map, b, error ) )
			return false;
		return WriteFile( path, b, error );
	}

	bool NarrowToStock( const Map &map, bool lossy, Bytes &out, std::string *error )
	{
		Narrow n = { lossy, error };
		Bytes lumps[StockLumps];
		std::int32_t versions[StockLumps] = {};
		bool compress[StockLumps] = {};
		for ( int i = 0; i < StockLumps; i++ )
		{
			compress[i] = map.stock[i].compressed;
			if ( i == GameLump )
				continue;
			if ( IsChangedLump( i ) )
			{
				if ( !NarrowLump( n, map, i, lumps[i], versions[i] ) || !n.ok )
					return false;
				// the version it had, when it came from a stock file
				if ( map.stockVersions[i] >= 0 )
					versions[i] = map.stockVersions[i];
			}
			else
			{
				lumps[i] = map.stock[i].data;
				versions[i] = map.stock[i].version;
			}
		}
		if ( !map.lightingLayers.faces.empty() && !lossy )
		{
			for ( std::size_t i = 0; i < map.lightingLayers.faces.size(); i++ )
				if ( map.lightingLayers.faces[i].sunVisibility != -1 || map.lightingLayers.faces[i].skyVisibility != -1 )
					return Fail( error, "LIGHTING_LAYERS[%zu]: stock has no visibility layers", i );
		}
		std::vector<GameLumpData> games;
		if ( !NarrowGameLumps( n, map, games ) || !n.ok )
			return false;

		out.assign( StockHeaderSize, 0 );
		StockLump table[StockLumps] = {};
		for ( int i = 0; i < StockLumps; i++ )
		{
			std::size_t ofs = AlignUp( out.size(), 4 );
			out.resize( ofs, 0 );
			if ( i == GameLump )
			{
				versions[i] = map.stock[GameLump].version;
				if ( games.empty() )
				{
					table[i] = { 0, 0, versions[i], 0 };
					continue;
				}
				Bytes b;
				Put( b, (std::int32_t)games.size() );
				std::size_t dirAt = b.size();
				b.resize( b.size() + games.size() * sizeof( stock::GameLump ) );
				for ( std::size_t g = 0; g < games.size(); g++ )
				{
					stock::GameLump e = { games[g].id, games[g].flags, games[g].version, games[g].data.empty() ? 0 : (std::int32_t)( ofs + b.size() ), (std::int32_t)games[g].data.size() };
					memcpy( b.data() + dirAt + g * sizeof( e ), &e, sizeof( e ) );
					PutBytes( b, games[g].data );
				}
				table[i] = { (std::int32_t)ofs, (std::int32_t)b.size(), versions[i], 0 };
				PutBytes( out, b );
				continue;
			}
			Bytes data = lumps[i];
			std::int32_t fourCC = 0;
			if ( compress[i] && !data.empty() )
			{
				Bytes packed;
				if ( !Compress( data, packed, error ) )
					return false;
				fourCC = (std::int32_t)data.size();
				data = std::move( packed );
			}
			if ( data.empty() )
			{
				table[i] = { 0, 0, versions[i], 0 };
				continue;
			}
			if ( (std::int64_t)( ofs + data.size() ) > StockOffsetLimit )
				return Fail( error, "%s would end past 2 GB", LumpName( i ) );
			table[i] = { (std::int32_t)ofs, (std::int32_t)data.size(), versions[i], fourCC };
			PutBytes( out, data );
		}
		std::int32_t head[2] = { Ident, map.stockBspVersion };
		memcpy( out.data(), head, 8 );
		memcpy( out.data() + 8, table, sizeof( table ) );
		memcpy( out.data() + 0x408, &map.mapRevision, 4 );
		return true;
	}

	bool WriteStock( const char *path, const Map &map, bool lossy, std::string *error )
	{
		Bytes b;
		if ( !NarrowToStock( map, lossy, b, error ) )
			return false;
		return WriteFile( path, b, error );
	}

	bool FitsStock( const Map &map, std::string *why )
	{
		Bytes b;
		return NarrowToStock( map, false, b, why );
	}

	std::string Compare( const Map &a, const Map &b )
	{
		char buf[256];
		if ( a.mapRevision != b.mapRevision || a.flags != b.flags || memcmp( a.coreMins, b.coreMins, sizeof( a.coreMins ) ) || memcmp( a.coreMaxs, b.coreMaxs, sizeof( a.coreMaxs ) ) )
			return "header";
		for ( int i = 0; i < StockLumps; i++ )
		{
			if ( IsChangedLump( i ) )
			{
				Bytes x = SerializeChanged( a, i ), y = SerializeChanged( b, i );
				if ( x != y )
				{
					std::size_t at = 0;
					while ( at < x.size() && at < y.size() && x[at] == y[at] )
						at++;
					snprintf( buf, sizeof( buf ), "%s: %zu vs %zu bytes, first difference at byte %zu", LumpName( i ), x.size(), y.size(), at );
					return buf;
				}
			}
			else if ( a.stock[i].data != b.stock[i].data || a.stock[i].version != b.stock[i].version )
			{
				snprintf( buf, sizeof( buf ), "%s: %zu vs %zu bytes", LumpName( i ), a.stock[i].data.size(), b.stock[i].data.size() );
				return buf;
			}
		}
		if ( SerializeLayers( a.lightingLayers ) != SerializeLayers( b.lightingLayers ) )
			return "LIGHTING_LAYERS";
		for ( int j = 0; j < GmxLumps; j++ )
			if ( a.gmxLumps[j].data != b.gmxLumps[j].data || a.gmxLumps[j].version != b.gmxLumps[j].version )
				return "GMX lump " + std::to_string( j );
		return std::string();
	}
}
