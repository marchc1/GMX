// gmxc: vbsp's .vmf handling, then the world as GMX lumps instead of a BSP tree (gmxmap.h).
// The world's brushes become convex pieces and their faces meshes, displacements and overlays meshes of their own,
// prop_static entities become instances and gmx_map's ground a heightfield. gmx_map's import brings a compiled map's
// world in the same way, and gmx_layer entities run GMX's generators over the ground (gmxc_layers.h): their triangles
// become colliding meshes and their props instances. vbsp then writes a stub map with the entities, the brush entities
// and one small brush, and the GMX lumps are added to it

#include "vbsp.h"
#include "disp_vbsp.h"
#include "builddisp.h"
#include "utilmatlib.h"
#include "gmxmaplib.h"
#include "gmxbsplib.h"
#include "gmxc_layers.h"
#include "gamebspfile.h"
#include "zip_utils.h"
#include "studio.h"
#include "filesystem.h"
#include "tier1/utlbuffer.h"
#include "mathlib/mathlib.h"

#include <algorithm>
#include <array>
#include <climits>
#include <cmath>
#include <cstdio>
#include <execution>
#include <atomic>
#include <functional>
#include <map>
#include <numeric>
#include <tuple>
#include <string>
#include <vector>

namespace
{
	// A stock server turns every client away from a GMX map. A GMX server has a gmx table, and the guard does nothing
	const char *GuardCode =
		"if gmx then return end "
		"hook.Add('CheckPassword', 'gmx_map', function() return false, 'This server is on a GMX map without GMX installed, so it can\\'t take players.\\n"
		"GMX: https://github.com/ACF-Team/GMX/releases/latest' end)";

	/// What a brush keeps of its contents as a piece. Area portals, origins and hints aren't pieces
	const int PieceContents = CONTENTS_SOLID | CONTENTS_WINDOW | CONTENTS_AUX | CONTENTS_GRATE | CONTENTS_SLIME | CONTENTS_WATER |
		CONTENTS_BLOCKLOS | CONTENTS_OPAQUE | CONTENTS_MOVEABLE | CONTENTS_PLAYERCLIP | CONTENTS_MONSTERCLIP | CONTENTS_LADDER;

	/// Faces with these aren't drawn
	const int UndrawnSurfaces = SURF_NODRAW | SURF_SKY | SURF_SKY2D | SURF_HINT | SURF_SKIP | SURF_TRIGGER;

	struct TileKey
	{
		int x, y, z;

		bool operator<( const TileKey &other ) const
		{
			if ( z != other.z )
				return z < other.z;
			if ( y != other.y )
				return y < other.y;
			return x < other.x;
		}
	};

	/// A face's lightmap is at most this many luxels on a side: larger faces get larger luxels
	const int MaxFaceLuxels = 256;
	/// A tile's meshes are by material, this bit on for the displacements' colliding meshes
	const std::uint32_t DisplacementMesh = 0x80000000u;
	/// And this one for overlays' meshes, drawn over faces and casting no shadow
	const std::uint32_t OverlayMesh = 0x40000000u;
	/// And this one for gmx_layers' meshes, which collide
	const std::uint32_t LayerMesh = 0x20000000u;
	/// Faces' lightmaps are laid out in rows at most this wide in a mesh's chart
	const int ChartWidth = 512;
	/// The white material far LOD meshes are drawn with (LodFlatLevel), in the map's pakfile
	const char *const LodFlatMaterial = "gmx/lod_flat";
	const char *const LodFlatVmt = "\"LightmappedGeneric\"\n{\n\t\"$basetexture\" \"lights/white\"\n}\n";

	struct MeshBuild
	{
		std::vector<gmxmap::Vertex> vertices;
		std::vector<std::uint32_t> indices;
		float luxelSize = 0.0f;

		/// A face's lightmap, w by h luxels, and its vertices from first up to the next face's
		struct Face
		{
			int w = 0;
			int h = 0;
			std::uint32_t first = 0;
		};
		std::vector<Face> faces;

		/// Takes a face's lightmap of w by h luxels, whose vertices come next. Its vertices' luxels are from its own corner
		/// (x and y are 0) until the chart is packed (PackChart)
		void Place( int w, int h, int &x, int &y )
		{
			faces.push_back( { w, h, (std::uint32_t)vertices.size() } );
			x = y = 0;
		}

		/// The face a vertex is in
		std::size_t FaceOf( std::uint32_t vertex ) const
		{
			auto after = std::upper_bound( faces.begin(), faces.end(), vertex, []( std::uint32_t v, const Face &face ) { return v < face.first; } );
			return (std::size_t)( after - faces.begin() ) - 1;
		}
	};

	/// Lays faces' lightmaps out in a chart: rows tallest first, a luxel between them. Each face's corner, and the chart's
	/// width and height
	void PackChart( const MeshBuild &mesh, const std::vector<std::size_t> &faces, std::vector<std::array<int, 2>> &corners, int &width,
		int &height )
	{
		std::size_t area = 0;
		int widest = 1;
		for ( auto f : faces )
		{
			area += (std::size_t)( mesh.faces[f].w + 1 ) * ( mesh.faces[f].h + 1 );
			widest = std::max( widest, mesh.faces[f].w );
		}
		int rowWidth = std::max( widest, std::min( ChartWidth, (int)ceil( sqrt( (double)area ) ) ) );
		std::vector<std::size_t> order( faces.size() );
		std::iota( order.begin(), order.end(), std::size_t{ 0 } );
		std::stable_sort( order.begin(), order.end(), [&]( std::size_t a, std::size_t b ) { return mesh.faces[faces[a]].h > mesh.faces[faces[b]].h; } );
		corners.assign( faces.size(), { 0, 0 } );
		int x = 0, y = 0, rowHeight = 0;
		width = 0;
		for ( auto k : order )
		{
			const auto &face = mesh.faces[faces[k]];
			if ( x > 0 && x + face.w > rowWidth )
			{
				y += rowHeight + 1;
				x = 0;
				rowHeight = 0;
			}
			corners[k] = { x, y };
			x += face.w + 1;
			rowHeight = std::max( rowHeight, face.h );
			width = std::max( width, corners[k][0] + face.w );
		}
		height = y + rowHeight;
	}

	struct TileBuild
	{
		DVector corner;
		std::map<std::uint32_t, MeshBuild> meshes;
		std::vector<gmxmap::Instance> instances;
		std::vector<std::uint32_t> hulls;
		bool solid = false;
		double mins[3] = { 1e300, 1e300, 1e300 };
		double maxs[3] = { -1e300, -1e300, -1e300 };

		void Add( const DVector &point )
		{
			for ( int i = 0; i < 3; ++i )
			{
				mins[i] = std::min( mins[i], point[i] );
				maxs[i] = std::max( maxs[i], point[i] );
			}
		}
	};

	struct MaterialInfo
	{
		std::uint32_t index = gmxmap::NoIndex;
		int width = 1;
		int height = 1;
		std::uint32_t flags = 0;
	};

	struct Ground
	{
		bool on = false;
		std::string material;
		double spacing = 512.0;
		double texelSize = 1.0;
		// flat
		double height = 0.0;
		double extent = 32768.0;
		// from a heightmap file
		std::vector<std::int16_t> heights;
		std::uint32_t columns = 0, rows = 0;
		double sourceSpacing = 1.0, originX = 0.0, originY = 0.0, scale = 1.0;
		// from a blend map file, four weights a sample
		std::vector<std::uint8_t> weights;
		std::uint32_t blendColumns = 0, blendRows = 0;
		double blendSpacing = 1.0, blendOriginX = 0.0, blendOriginY = 0.0;
	};

	struct Sea
	{
		bool on = false;
		double surface = 0.0;
		double depth = 8192.0;
		std::string material;
		std::string underside;
	};

	/// How a face is textured and lightmapped: its texels are a point's dot with u and v plus the shifts, as texinfo_t's
	/// texture vectors, and its luxels go along luxelU and luxelV, luxelSize units apart
	struct FaceTexture
	{
		std::string name;
		DVector u, v;
		double shiftU = 0.0, shiftV = 0.0;
		DVector luxelU, luxelV;
		double luxelSize = 16.0;
	};

	/// A drawn face, for overlays to go on
	struct FaceTarget
	{
		std::vector<DVector> points;
		DVector normal;
		double dist = 0.0;
		FaceTexture texture;
	};

	/// A gmx_layer's own keys for how gmxc stores what it makes
	struct LayerStorage
	{
		std::string name;
		/// Its meshes' luxels
		double luxelSize = 16.0;
		/// Its props: prop_static's solid, disableshadows and disablevertexlighting
		bool solid = true;
		bool castsShadows = true;
		bool vertexLit = true;
	};

	struct Builder
	{
		double tileSize = gmxmap::DefaultTileSize;
		gmxmap::StringTable strings;
		std::vector<gmxmap::Material> materials;
		std::map<std::string, MaterialInfo> materialInfo;
		std::vector<gmxmap::Hull> hulls;
		gmxmap::HullData hullData;
		std::vector<gmxmap::Model> models;
		std::map<std::string, std::uint32_t> modelIndex;
		std::map<TileKey, TileBuild> tiles;
		Ground ground;
		Sea sea;
		/// gmx_map's lighting, worldgen, ground_luxel_size and light_compression
		gmxmap::LightingMode lighting = gmxmap::Lightmapped;
		gmxmap::WorldGeneration worldGeneration = gmxmap::VbspGeneration;
		double groundLuxelSize = gmxmap::DefaultGroundLuxelSize;
		gmxmap::LightCompression lightCompression = gmxmap::LzmaLight;
		/// gmx_map's import: a compiled map brought in, moved by importOrigin
		std::string importMap;
		DVector importOrigin = DVector( 0, 0, 0 );
		int displacements = 0;
		int overlays = 0;
		/// The gmx_layers, in the map's order, and how what each makes is stored
		std::vector<gmxc::LayerSettings> layers;
		std::vector<LayerStorage> layerStorage;
		int layerTriangles = 0;
		int layerProps = 0;
		int removedOverlays = 0;
		/// The world's drawn faces by side id, for overlays
		std::map<int, FaceTarget> drawnSides;
	};

	Builder *g_Builder = nullptr;

	std::string NormalizedPath( const char *text )
	{
		std::string out( text );
		for ( auto &c : out )
		{
			if ( c == '\\' )
				c = '/';
			c = (char)tolower( (unsigned char)c );
		}
		return out;
	}

	bool IsPowerOfTwo( double value )
	{
		if ( value < 1.0 || value != floor( value ) )
			return false;
		auto bits = (unsigned long long)value;
		return ( bits & ( bits - 1 ) ) == 0;
	}

	int TileIndex( double coordinate, double tileSize )
	{
		return (int)floor( coordinate / tileSize );
	}

	TileBuild &TileAt( const DVector &point )
	{
		auto &builder = *g_Builder;
		TileKey key{ TileIndex( point.x, builder.tileSize ), TileIndex( point.y, builder.tileSize ), TileIndex( point.z, builder.tileSize ) };
		auto found = builder.tiles.find( key );
		if ( found != builder.tiles.end() )
			return found->second;
		auto &tile = builder.tiles[key];
		tile.corner = DVector( key.x * builder.tileSize, key.y * builder.tileSize, key.z * builder.tileSize );
		return tile;
	}

	bool Equals( const char *a, const char *b )
	{
		return a && b && !stricmp( a, b );
	}

	bool True( const char *value )
	{
		return value && ( !strcmp( value, "1" ) || !stricmp( value, "true" ) );
	}

	const MaterialInfo &MaterialOf( const std::string &name )
	{
		auto &builder = *g_Builder;
		auto lower = NormalizedPath( name.c_str() );
		auto found = builder.materialInfo.find( lower );
		if ( found != builder.materialInfo.end() )
			return found->second;

		MaterialInfo info;
		gmxmap::Material material{};
		material.name = builder.strings.Add( lower );
		material.surfaceProp = gmxmap::NoIndex;
		material.reflectivity[0] = material.reflectivity[1] = material.reflectivity[2] = 0.5f;
		material.surfaceFlags = (std::uint32_t)textureref[FindMiptex( lower.c_str() )].flags;
		bool exists = false;
		MaterialSystemMaterial_t handle = FindMaterial( lower.c_str(), &exists, false );
		if ( exists )
		{
			GetMaterialDimensions( handle, &info.width, &info.height );
			const char *surfaceProp = GetMaterialVar( handle, "$surfaceprop" );
			if ( surfaceProp && *surfaceProp )
				material.surfaceProp = builder.strings.Add( NormalizedPath( surfaceProp ) );
			GetMaterialReflectivity( handle, material.reflectivity );
			const char *shader = GetMaterialShaderName( handle );
			if ( Equals( shader, "Lightmapped_4WayBlend" ) )
				material.flags |= gmxmap::MaterialFourWayBlend;
			if ( Equals( shader, "Water" ) )
				material.flags |= gmxmap::MaterialWater;
			if ( True( GetMaterialVar( handle, "$translucent" ) ) )
				material.flags |= gmxmap::MaterialTranslucent;
			const char *bump = GetMaterialVar( handle, "$bumpmap" );
			if ( bump && *bump )
				material.flags |= gmxmap::MaterialBumped;
		}
		else
		{
			Warning( "gmxc: material %s isn't there\n", lower.c_str() );
		}
		info.width = std::max( info.width, 1 );
		info.height = std::max( info.height, 1 );
		info.flags = material.flags;
		info.index = (std::uint32_t)builder.materials.size();
		builder.materials.push_back( material );
		return builder.materialInfo.emplace( lower, info ).first->second;
	}

	/// What's taken off a texture coordinate so it stays small: whole textures
	double TextureOrigin( double coordinate, int size )
	{
		return floor( coordinate / size ) * size;
	}

	void SetBounds( float *mins, float *maxs, const TileBuild &tile )
	{
		for ( int i = 0; i < 3; ++i )
		{
			bool empty = tile.mins[i] > tile.maxs[i];
			mins[i] = empty ? 0.0f : (float)( tile.mins[i] - tile.corner[i] );
			maxs[i] = empty ? 0.0f : (float)( tile.maxs[i] - tile.corner[i] );
		}
	}

	FaceTexture TextureOf( const brush_texture_t &texture )
	{
		FaceTexture out;
		out.name = texture.name;
		double scaleU = texture.textureWorldUnitsPerTexel[0] ? texture.textureWorldUnitsPerTexel[0] : 1.0;
		double scaleV = texture.textureWorldUnitsPerTexel[1] ? texture.textureWorldUnitsPerTexel[1] : 1.0;
		out.u = texture.UAxis * ( 1.0 / scaleU );
		out.v = texture.VAxis * ( 1.0 / scaleV );
		out.shiftU = texture.shift[0];
		out.shiftV = texture.shift[1];
		out.luxelU = texture.UAxis;
		out.luxelV = texture.VAxis;
		VectorNormalize( out.luxelU );
		VectorNormalize( out.luxelV );
		out.luxelSize = texture.lightmapWorldUnitsPerLuxel > 0.0f ? texture.lightmapWorldUnitsPerLuxel : 16.0;
		return out;
	}

	/// Where a face's luxels are in its mesh's chart
	struct LuxelPlace
	{
		DVector axisU, axisV;
		double luxelSize = 16.0;
		double lowU = 0.0, lowV = 0.0;
		int chartX = 0, chartY = 0;

		void Set( gmxmap::Vertex &vertex, const DVector &p ) const
		{
			vertex.luxel[0] = (float)( DotProduct( p, axisU ) / luxelSize - lowU + 0.5 + chartX );
			vertex.luxel[1] = (float)( DotProduct( p, axisV ) / luxelSize - lowV + 0.5 + chartY );
		}
	};

	/// A face's lightmap as vbsp sizes one, placed in the mesh's chart: the texture's axes in luxels, from the luxel below
	/// its lowest point
	LuxelPlace PlaceLuxels( MeshBuild &mesh, const FaceTexture &texture, const DVector *points, int count )
	{
		LuxelPlace place;
		place.axisU = texture.luxelU;
		place.axisV = texture.luxelV;
		place.luxelSize = texture.luxelSize;
		double low[2], high[2];
		auto extents = [&]() {
			low[0] = low[1] = 1e300;
			high[0] = high[1] = -1e300;
			for ( int i = 0; i < count; ++i )
			{
				double at[2] = { DotProduct( points[i], place.axisU ) / place.luxelSize, DotProduct( points[i], place.axisV ) / place.luxelSize };
				for ( int k = 0; k < 2; ++k )
				{
					low[k] = std::min( low[k], at[k] );
					high[k] = std::max( high[k], at[k] );
				}
			}
		};
		extents();
		double widest = std::max( ceil( high[0] ) - floor( low[0] ), ceil( high[1] ) - floor( low[1] ) ) + 1.0;
		if ( widest > MaxFaceLuxels )
		{
			place.luxelSize *= widest / ( MaxFaceLuxels - 1 );
			extents();
		}
		place.lowU = floor( low[0] );
		place.lowV = floor( low[1] );
		int luxelsU = (int)( ceil( high[0] ) - place.lowU ) + 1;
		int luxelsV = (int)( ceil( high[1] ) - place.lowV ) + 1;
		mesh.Place( luxelsU, luxelsV, place.chartX, place.chartY );
		mesh.luxelSize = mesh.luxelSize > 0.0f ? std::min( mesh.luxelSize, (float)place.luxelSize ) : (float)place.luxelSize;
		return place;
	}

	/// A convex polygon's fan, clockwise seen from the front as Source's
	void AddFan( MeshBuild &mesh, std::uint32_t first, const DVector *points, int count, const DVector &front )
	{
		for ( int i = 1; i + 1 < count; ++i )
		{
			std::uint32_t a = first, b = first + i, c = first + i + 1;
			if ( DotProduct( CrossProduct( points[i] - points[0], points[i + 1] - points[0] ), front ) > 0.0 )
				std::swap( b, c );
			mesh.indices.push_back( a );
			mesh.indices.push_back( b );
			mesh.indices.push_back( c );
		}
	}

	/// A face as triangles in its tile's mesh of its material, clockwise seen from the front as Source's
	void AddFace( TileBuild &tile, const DVector *points, int count, const DVector &front, const FaceTexture &texture )
	{
		if ( count < 3 )
			return;
		const auto &material = MaterialOf( texture.name );
		auto &mesh = tile.meshes[material.index];
		auto first = (std::uint32_t)mesh.vertices.size();
		double originU = TextureOrigin( DotProduct( tile.corner, texture.u ) + texture.shiftU, material.width );
		double originV = TextureOrigin( DotProduct( tile.corner, texture.v ) + texture.shiftV, material.height );
		auto normal = gmxmap::PackNormal( (float)front.x, (float)front.y, (float)front.z );
		auto luxels = PlaceLuxels( mesh, texture, points, count );
		for ( int i = 0; i < count; ++i )
		{
			const DVector &p = points[i];
			gmxmap::Vertex vertex{};
			for ( int axis = 0; axis < 3; ++axis )
				vertex.position[axis] = (float)( p[axis] - tile.corner[axis] );
			vertex.normal = normal;
			vertex.uv[0] = (float)( DotProduct( p, texture.u ) + texture.shiftU - originU );
			vertex.uv[1] = (float)( DotProduct( p, texture.v ) + texture.shiftV - originV );
			luxels.Set( vertex, p );
			vertex.colour = 0xFFFFFFFFu;
			mesh.vertices.push_back( vertex );
			tile.Add( p );
		}
		AddFan( mesh, first, points, count, front );
	}

	/// A brush side: its plane and, unless it's a bevel, its face
	struct SideInput
	{
		DVector normal;
		double dist = 0.0;
		bool bevel = false;
		std::vector<DVector> points;
		/// No name for none
		FaceTexture texture;
		bool drawn = false;
	};

	/// A brush as a convex piece of its tile, and its drawn sides as faces
	void AddBrush( const std::vector<SideInput> &sides, int contents, const DVector &mins, const DVector &maxs )
	{
		auto &builder = *g_Builder;
		DVector center = ( mins + maxs ) * 0.5;
		auto &tile = TileAt( center );
		std::uint32_t brushMaterial = gmxmap::NoIndex;
		for ( const auto &side : sides )
		{
			if ( !side.bevel && !side.texture.name.empty() )
			{
				brushMaterial = MaterialOf( side.texture.name ).index;
				break;
			}
		}

		gmxmap::Hull hull{};
		hull.contents = (std::uint32_t)( contents & PieceContents );
		hull.material = brushMaterial;
		hull.vertexFirst = (std::uint32_t)builder.hullData.vertices.size();
		hull.planeFirst = (std::uint32_t)builder.hullData.planes.size();
		for ( const auto &side : sides )
		{
			gmxmap::HullPlane out{};
			for ( int axis = 0; axis < 3; ++axis )
				out.normal[axis] = (float)side.normal[axis];
			out.distance = (float)( side.dist - DotProduct( side.normal, tile.corner ) );
			out.material = !side.bevel && !side.texture.name.empty() ? MaterialOf( side.texture.name ).index : brushMaterial;
			builder.hullData.planes.push_back( out );
			if ( side.bevel || side.points.empty() )
				continue;
			for ( const auto &point : side.points )
			{
				DVector local = point - tile.corner;
				bool known = false;
				for ( std::uint32_t v = hull.vertexFirst; v < builder.hullData.vertices.size() && !known; ++v )
				{
					const float *at = builder.hullData.vertices[v].position;
					known = fabs( at[0] - local.x ) < 0.01 && fabs( at[1] - local.y ) < 0.01 && fabs( at[2] - local.z ) < 0.01;
				}
				if ( !known )
					builder.hullData.vertices.push_back( { { (float)local.x, (float)local.y, (float)local.z } } );
			}
			tile.Add( side.points[0] );
			if ( side.drawn )
				AddFace( tile, side.points.data(), (int)side.points.size(), side.normal, side.texture );
		}
		hull.vertexCount = (std::uint32_t)builder.hullData.vertices.size() - hull.vertexFirst;
		hull.planeCount = (std::uint32_t)builder.hullData.planes.size() - hull.planeFirst;
		tile.hulls.push_back( (std::uint32_t)builder.hulls.size() );
		builder.hulls.push_back( hull );
		tile.Add( mins );
		tile.Add( maxs );
		if ( contents & CONTENTS_SOLID )
			tile.solid = true;
	}

	void CollectBrush( mapbrush_t *b )
	{
		auto &builder = *g_Builder;
		if ( b->numsides <= 0 || !( b->contents & PieceContents ) )
			return;
		if ( b->mins[0] > b->maxs[0] )
			return;
		CMapFile *map = g_MainMap;
		std::vector<SideInput> sides( b->numsides );
		for ( int i = 0; i < b->numsides; ++i )
		{
			const side_t &side = b->original_sides[i];
			const plane_t &plane = map->mapplanes[side.planenum];
			const auto &texture = map->side_brushtextures[&side - map->brushsides];
			auto &in = sides[i];
			in.normal = plane.normal;
			in.dist = plane.dist;
			in.bevel = side.bevel != 0;
			if ( texture.name[0] )
				in.texture = TextureOf( texture );
			if ( !side.bevel && side.winding )
				in.points.assign( side.winding->p, side.winding->p + side.winding->numpoints );
			in.drawn = !in.bevel && in.points.size() >= 3 && !( side.surf & UndrawnSurfaces ) && texture.name[0];
			if ( in.drawn )
				builder.drawnSides[side.id] = { in.points, in.normal, in.dist, in.texture };
		}
		AddBrush( sides, b->contents, b->mins, b->maxs );
	}

	/// A displacement's base face and what's stored at its vertices
	struct DisplacementInput
	{
		DVector corners[4];
		DVector start;
		FaceTexture texture;
		int contents = 0;
		int power = 0;
		int minTess = 0;
		float smoothingAngle = 0.0f;
		/// Each vertex's offset as a direction and a distance, and its blend alpha
		const Vector *vectors = nullptr;
		const float *dists = nullptr;
		const float *alphas = nullptr;
	};

	/// A displacement as triangles in its tile's colliding mesh of its material: CCoreDispInfo built as
	/// DispMapToCoreDispInfo builds it, its texture coordinates spread from its base face's corners as the engine's, and a
	/// block of its mesh's chart for its luxels
	void AddDisplacement( const DisplacementInput &disp )
	{
		DVector center = ( disp.corners[0] + disp.corners[1] + disp.corners[2] + disp.corners[3] ) * 0.25;
		auto &tile = TileAt( center );
		const auto &material = MaterialOf( disp.texture.name );
		auto &mesh = tile.meshes[material.index | DisplacementMesh];
		const auto &texture = disp.texture;
		double originU = TextureOrigin( DotProduct( tile.corner, texture.u ) + texture.shiftU, material.width );
		double originV = TextureOrigin( DotProduct( tile.corner, texture.v ) + texture.shiftV, material.height );

		CCoreDispInfo core;
		CCoreDispSurface *surf = core.GetSurface();
		int contents = disp.contents;
		if ( !( contents & ( ALL_VISIBLE_CONTENTS | CONTENTS_PLAYERCLIP | CONTENTS_MONSTERCLIP ) ) )
			contents |= CONTENTS_SOLID;
		surf->SetContents( contents );
		surf->SetPointCount( 4 );
		for ( int i = 0; i < 4; ++i )
		{
			const DVector &p = disp.corners[i];
			surf->SetPoint( i, ToVector( p - tile.corner ) );
			surf->SetTexCoord( i, Vector2D( (float)( DotProduct( p, texture.u ) + texture.shiftU - originU ),
				(float)( DotProduct( p, texture.v ) + texture.shiftV - originV ) ) );
		}
		surf->SetPointStart( ToVector( disp.start - tile.corner ) );
		surf->FindSurfPointStartIndex();
		surf->AdjustSurfPointData();
		Vector luxelU = ToVector( texture.luxelU * ( 1.0 / texture.luxelSize ) );
		Vector luxelV = ToVector( texture.luxelV * ( 1.0 / texture.luxelSize ) );
		int luxelSize = std::max( (int)texture.luxelSize, 1 );
		surf->CalcLuxelCoords( luxelSize, false, luxelU, luxelV );

		int size = ( ( 1 << disp.power ) + 1 ) * ( ( 1 << disp.power ) + 1 );
		static Vector vectors[MAX_DISPVERTS];
		static float dists[MAX_DISPVERTS];
		static float alphas[MAX_DISPVERTS];
		for ( int j = 0; j < size; ++j )
		{
			vectors[j] = disp.vectors[j];
			dists[j] = disp.dists[j];
			alphas[j] = disp.alphas[j];
		}
		core.InitDispInfo( disp.power, disp.minTess, disp.smoothingAngle, alphas, vectors, dists );
		core.Create();

		int chartX = 0, chartY = 0;
		mesh.Place( surf->GetLuxelU() + 1, surf->GetLuxelV() + 1, chartX, chartY );
		mesh.luxelSize = mesh.luxelSize > 0.0f ? std::min( mesh.luxelSize, (float)luxelSize ) : (float)luxelSize;
		auto first = (std::uint32_t)mesh.vertices.size();
		for ( int i = 0; i < core.GetSize(); ++i )
		{
			const Vector &p = core.GetVert( i );
			const Vector &n = core.GetNormal( i );
			Vector2D uv, luxel;
			core.GetTexCoord( i, uv );
			core.GetLuxelCoord( 0, i, luxel );
			gmxmap::Vertex vertex{};
			vertex.position[0] = p.x;
			vertex.position[1] = p.y;
			vertex.position[2] = p.z;
			vertex.normal = gmxmap::PackNormal( n.x, n.y, n.z );
			vertex.uv[0] = uv.x;
			vertex.uv[1] = uv.y;
			vertex.luxel[0] = luxel.x + chartX;
			vertex.luxel[1] = luxel.y + chartY;
			// the blend between its material's two textures, as vertex alpha
			auto alpha = (std::uint32_t)std::clamp( (int)( core.GetAlpha( i ) + 0.5f ), 0, 255 );
			vertex.colour = ( alpha << 24 ) | 0x00FFFFFFu;
			mesh.vertices.push_back( vertex );
			tile.Add( DVector( p.x, p.y, p.z ) + tile.corner );
		}
		for ( int t = 0; t < core.GetTriCount(); ++t )
		{
			unsigned short a, b, c;
			core.GetTriIndices( t, a, b, c );
			mesh.indices.push_back( first + a );
			mesh.indices.push_back( first + b );
			mesh.indices.push_back( first + c );
		}
		if ( contents & CONTENTS_SOLID )
			tile.solid = true;
		++g_Builder->displacements;
	}

	void CollectDisplacement( mapdispinfo_t &disp )
	{
		const face_t &face = disp.face;
		const side_t *side = face.originalface;
		const winding_t *w = face.w ? face.w : ( side ? side->winding : NULL );
		if ( !side || !w || w->numpoints != 4 || face.texinfo < 0 )
			return;
		CMapFile *map = g_MainMap;
		const auto &texture = map->side_brushtextures[side - map->brushsides];
		if ( !texture.name[0] || ( side->surf & UndrawnSurfaces ) )
			return;
		DisplacementInput in;
		for ( int i = 0; i < 4; ++i )
			in.corners[i] = w->p[i];
		in.start = disp.startPositionD;
		in.texture = TextureOf( texture );
		// vbsp's texinfo: its luxels may be larger than the side asked for
		const texinfo_t &info = texinfo[face.texinfo];
		Vector luxelU( info.lightmapVecsLuxelsPerWorldUnits[0][0], info.lightmapVecsLuxelsPerWorldUnits[0][1], info.lightmapVecsLuxelsPerWorldUnits[0][2] );
		if ( luxelU.Length() > 0.0f )
			in.texture.luxelSize = (int)( 1.0f / luxelU.Length() );
		in.contents = face.contents;
		in.power = disp.power;
		in.minTess = disp.minTess;
		in.smoothingAngle = disp.smoothingAngle;
		int size = ( ( 1 << disp.power ) + 1 ) * ( ( 1 << disp.power ) + 1 );
		static Vector vectors[MAX_DISPVERTS];
		static float dists[MAX_DISPVERTS];
		for ( int j = 0; j < size; ++j )
		{
			Vector v;
			VectorScale( disp.vectorDisps[j], disp.dispDists[j], v );
			VectorAdd( v, disp.vectorOffsets[j], v );
			dists[j] = VectorLength( v );
			VectorNormalize( v );
			vectors[j] = v;
		}
		in.vectors = vectors;
		in.dists = dists;
		in.alphas = disp.alphaValues;
		AddDisplacement( in );
	}

	struct Point2
	{
		double a = 0.0, b = 0.0;
	};

	double Cross2( const Point2 &from, const Point2 &to, const Point2 &p )
	{
		return ( to.a - from.a ) * ( p.b - from.b ) - ( to.b - from.b ) * ( p.a - from.a );
	}

	/// The polygon's part on the inside of the line from one point to another, inside being sign's side
	std::vector<Point2> ClipToLine( const std::vector<Point2> &polygon, const Point2 &from, const Point2 &to, double sign )
	{
		std::vector<Point2> out;
		for ( size_t i = 0; i < polygon.size(); ++i )
		{
			const auto &p = polygon[i];
			const auto &q = polygon[( i + 1 ) % polygon.size()];
			double dp = Cross2( from, to, p ) * sign;
			double dq = Cross2( from, to, q ) * sign;
			if ( dp >= 0.0 )
				out.push_back( p );
			if ( ( dp >= 0.0 ) != ( dq >= 0.0 ) )
			{
				double f = dp / ( dp - dq );
				out.push_back( { p.a + ( q.a - p.a ) * f, p.b + ( q.b - p.b ) * f } );
			}
		}
		return out;
	}

	/// s and t of a point in the quad, where corner 0 is 0, 0, corner 1 is 0, 1, corner 2 is 1, 1 and corner 3 is 1, 0:
	/// the bilinear map's inverse, by Newton's method
	void QuadCoords( const Point2 *quad, const Point2 &p, double &s, double &t )
	{
		Point2 alongS{ quad[3].a - quad[0].a, quad[3].b - quad[0].b };
		Point2 alongT{ quad[1].a - quad[0].a, quad[1].b - quad[0].b };
		Point2 twist{ quad[0].a - quad[1].a + quad[2].a - quad[3].a, quad[0].b - quad[1].b + quad[2].b - quad[3].b };
		s = t = 0.5;
		for ( int i = 0; i < 16; ++i )
		{
			double fa = quad[0].a + s * alongS.a + t * alongT.a + s * t * twist.a - p.a;
			double fb = quad[0].b + s * alongS.b + t * alongT.b + s * t * twist.b - p.b;
			double dsa = alongS.a + t * twist.a, dsb = alongS.b + t * twist.b;
			double dta = alongT.a + s * twist.a, dtb = alongT.b + s * twist.b;
			double det = dsa * dtb - dsb * dta;
			if ( fabs( det ) < 1e-12 )
				return;
			s -= ( fa * dtb - fb * dta ) / det;
			t -= ( dsa * fb - dsb * fa ) / det;
		}
	}

	/// An overlay's quad: its corners in its basis from its origin, and the texture coordinates across it
	struct OverlayShape
	{
		std::string material;
		DVector origin, u, v, normal;
		Point2 quad[4];
		double startU = 0.0, endU = 1.0, startV = 0.0, endV = 1.0;
	};

	/// An overlay as its pieces on the faces it's on, in their tiles' overlay meshes of its material. Each face goes into
	/// the overlay's basis, is clipped to the overlay's quad there and goes back onto the face along the basis normal.
	/// The quad's corners take StartU StartV, StartU EndV, EndU EndV and EndU StartV, as the engine's do.
	/// Its render order and fade distances aren't kept. False when it's on none of them
	bool AddOverlay( const OverlayShape &overlay, const std::vector<const FaceTarget *> &faces )
	{
		if ( overlay.material.empty() )
			return false;
		const Point2 *quad = overlay.quad;
		double area = 0.0;
		for ( int i = 0; i < 4; ++i )
			area += quad[i].a * quad[( i + 1 ) % 4].b - quad[( i + 1 ) % 4].a * quad[i].b;
		if ( fabs( area ) < 1e-6 )
			return false;
		const auto &material = MaterialOf( overlay.material );
		const DVector &origin = overlay.origin;
		bool placed = false;
		for ( const FaceTarget *face : faces )
		{
			double facing = DotProduct( face->normal, overlay.normal );
			if ( facing < 0.01 )
				continue;
			std::vector<Point2> polygon;
			for ( const auto &point : face->points )
			{
				DVector d = point - origin;
				polygon.push_back( { DotProduct( d, overlay.u ), DotProduct( d, overlay.v ) } );
			}
			for ( int k = 0; k < 4 && polygon.size() >= 3; ++k )
				polygon = ClipToLine( polygon, quad[k], quad[( k + 1 ) % 4], area > 0.0 ? 1.0 : -1.0 );
			if ( polygon.size() < 3 )
				continue;

			std::vector<DVector> points;
			for ( const auto &p : polygon )
			{
				DVector start = origin + overlay.u * p.a + overlay.v * p.b;
				points.push_back( start + overlay.normal * ( ( face->dist - DotProduct( face->normal, start ) ) / facing ) );
			}
			DVector center( 0, 0, 0 );
			for ( const auto &p : points )
				center += p;
			center *= 1.0 / points.size();
			auto &tile = TileAt( center );
			auto &mesh = tile.meshes[material.index | OverlayMesh];
			auto luxels = PlaceLuxels( mesh, face->texture, points.data(), (int)points.size() );
			auto normal = gmxmap::PackNormal( (float)face->normal.x, (float)face->normal.y, (float)face->normal.z );
			auto first = (std::uint32_t)mesh.vertices.size();
			for ( size_t i = 0; i < points.size(); ++i )
			{
				double s = 0.0, t = 0.0;
				QuadCoords( quad, polygon[i], s, t );
				gmxmap::Vertex vertex{};
				for ( int axis = 0; axis < 3; ++axis )
					vertex.position[axis] = (float)( points[i][axis] - tile.corner[axis] );
				vertex.normal = normal;
				vertex.uv[0] = (float)( ( overlay.startU + s * ( overlay.endU - overlay.startU ) ) * material.width );
				vertex.uv[1] = (float)( ( overlay.startV + t * ( overlay.endV - overlay.startV ) ) * material.height );
				luxels.Set( vertex, points[i] );
				vertex.colour = 0xFFFFFFFFu;
				mesh.vertices.push_back( vertex );
				tile.Add( points[i] );
			}
			AddFan( mesh, first, points.data(), (int)points.size(), face->normal );
			placed = true;
		}
		return placed;
	}

	/// An info_overlay on the world faces it lists
	bool CollectOverlay( const mapoverlay_t &overlay )
	{
		auto &builder = *g_Builder;
		OverlayShape shape;
		shape.material = overlay.szMaterialName;
		shape.origin = overlay.vecOrigin;
		for ( int i = 0; i < 4; ++i )
			shape.quad[i] = { overlay.vecUVPoints[i].x, overlay.vecUVPoints[i].y };
		shape.startU = overlay.flU[0];
		shape.endU = overlay.flU[1];
		shape.startV = overlay.flV[0];
		shape.endV = overlay.flV[1];
		const Vector *basis = overlay.vecBasis;
		shape.u = DVector( basis[0].x, basis[0].y, basis[0].z );
		shape.v = DVector( basis[1].x, basis[1].y, basis[1].z );
		shape.normal = DVector( basis[2].x, basis[2].y, basis[2].z );
		std::vector<const FaceTarget *> faces;
		for ( int i = 0; i < overlay.aSideList.Count(); ++i )
		{
			auto found = builder.drawnSides.find( overlay.aSideList[i] );
			if ( found != builder.drawnSides.end() )
				faces.push_back( &found->second );
		}
		return AddOverlay( shape, faces );
	}

	/// A game model in the library, once
	std::uint32_t StudioModelOf( const std::string &path )
	{
		auto &builder = *g_Builder;
		auto found = builder.modelIndex.find( path );
		if ( found != builder.modelIndex.end() )
			return found->second;
		gmxmap::Model model{};
		model.kind = gmxmap::StudioModel;
		model.name = builder.strings.Add( path );
		model.meshFirst = model.hullFirst = model.lodFirst = gmxmap::NoIndex;
		CUtlBuffer buffer;
		if ( g_pFullFileSystem->ReadFile( path.c_str(), NULL, buffer ) && buffer.TellPut() >= (int)sizeof( studiohdr_t ) &&
			!strncmp( (const char *)buffer.Base(), "IDST", 4 ) )
		{
			const studiohdr_t *header = (const studiohdr_t *)buffer.Base();
			for ( int i = 0; i < 3; ++i )
			{
				model.boundsMin[i] = header->hull_min[i];
				model.boundsMax[i] = header->hull_max[i];
			}
		}
		else
		{
			Warning( "gmxc: model %s isn't there\n", path.c_str() );
			for ( int i = 0; i < 3; ++i )
			{
				model.boundsMin[i] = -64.0f;
				model.boundsMax[i] = 64.0f;
			}
		}
		auto index = (std::uint32_t)builder.models.size();
		builder.models.push_back( model );
		builder.modelIndex.emplace( path, index );
		return index;
	}

	/// A static prop as an instance of its model in its tile
	void AddInstance( const std::string &path, const DVector &origin, const QAngle &angles, float scale, int skin, bool solid,
		bool castsShadows, bool vertexLit, float fadeMin, float fadeMax )
	{
		auto &builder = *g_Builder;
		Quaternion rotation;
		AngleQuaternion( angles, rotation );

		gmxmap::Instance instance{};
		instance.origin[0] = origin.x;
		instance.origin[1] = origin.y;
		instance.origin[2] = origin.z;
		instance.rotation[0] = rotation.x;
		instance.rotation[1] = rotation.y;
		instance.rotation[2] = rotation.z;
		instance.rotation[3] = rotation.w;
		instance.scale = scale > 0.0f ? scale : 1.0f;
		instance.model = StudioModelOf( path );
		instance.skin = (std::uint32_t)std::max( 0, skin );
		if ( solid )
			instance.flags |= gmxmap::InstanceSolid;
		if ( castsShadows )
			instance.flags |= gmxmap::InstanceCastsShadows;
		if ( !vertexLit )
			instance.flags |= gmxmap::InstanceNoVertexLight;
		instance.fadeMin = std::max( 0.0f, fadeMin );
		instance.fadeMax = std::max( 0.0f, fadeMax );

		auto &tile = TileAt( origin );
		tile.instances.push_back( instance );
		const auto &model = builder.models[instance.model];
		double radius = 0.0;
		for ( int i = 0; i < 3; ++i )
			radius = std::max( radius, (double)std::max( fabs( model.boundsMin[i] ), fabs( model.boundsMax[i] ) ) );
		radius *= instance.scale * sqrt( 3.0 );
		tile.Add( origin - DVector( radius, radius, radius ) );
		tile.Add( origin + DVector( radius, radius, radius ) );
	}

	void CollectStaticProp( entity_t *entity )
	{
		const char *modelName = ValueForKey( entity, "model" );
		if ( !*modelName )
			return;
		DVector origin;
		GetDVectorForKey( entity, "origin", origin );
		QAngle angles;
		GetAnglesForKey( entity, "angles", angles );
		AddInstance( NormalizedPath( modelName ), origin, angles, FloatForKeyWithDefault( entity, "modelscale", 1.0f ), IntForKey( entity, "skin" ),
			IntForKeyWithDefault( entity, "solid", 6 ) != 0, !IntForKey( entity, "disableshadows" ), !IntForKey( entity, "disablevertexlighting" ),
			FloatForKey( entity, "fademindist" ), FloatForKey( entity, "fademaxdist" ) );
	}

	/// The stub's faces as having no lightmaps: no styles and no samples. vbsp leaves each face four style 0 lightmaps at
	/// offset 0, which the engine reads out of the stub's 4 bytes of lighting, and moves about in them when it drops styles
	/// that are all dark (its face lighting setup, the memmove at engine.dll 0x180119763 in 2026.12.03), writing over the heap
	void UnlightStubFaces( std::vector<std::uint8_t> &stub )
	{
		dheader_t header;
		if ( stub.size() < sizeof( header ) )
			Error( "gmxc: the stub is too short to be a map\n" );
		memcpy( &header, stub.data(), sizeof( header ) );
		for ( int lump : { LUMP_FACES, LUMP_ORIGINALFACES, LUMP_FACES_HDR } )
		{
			const lump_t &l = header.lumps[lump];
			if ( l.filelen <= 0 )
				continue;
			if ( l.uncompressedSize != 0 || l.fileofs < 0 || (size_t)l.fileofs + l.filelen > stub.size() )
				Error( "gmxc: the stub's lump %d isn't plain face records\n", lump );
			for ( int at = 0; at + (int)sizeof( dface_t ) <= l.filelen; at += sizeof( dface_t ) )
			{
				std::uint8_t *face = stub.data() + l.fileofs + at;
				memset( face + offsetof( dface_t, styles ), 255, MAXLIGHTMAPS );
				const int none = -1;
				memcpy( face + offsetof( dface_t, lightofs ), &none, sizeof( none ) );
			}
		}
	}

	/// The world's brushes give way to one small one, out of the way, which keeps the stub a map the engine loads. The engine
	/// wants it to have faces, and lighting data: a map without any is drawn fullbright, models and all
	void MakeStubBrush( entity_t *world )
	{
		CMapFile *map = g_MainMap;
		for ( int i = 0; i < world->numbrushes; ++i )
			map->mapbrushes[world->firstbrush + i].numsides = 0;
		if ( map->nummapbrushsides + 6 > MAX_MAP_BRUSHSIDES )
			Error( "gmxc: no brush sides left for the stub\n" );
		if ( world->numbrushes == 0 )
		{
			if ( map->nummapbrushes >= MAX_MAP_BRUSHES )
				Error( "gmxc: no brushes left for the stub\n" );
			world->firstbrush = map->nummapbrushes++;
		}
		world->numbrushes = 1;
		mapbrush_t *b = &map->mapbrushes[world->firstbrush];
		b->entitynum = 0;
		b->brushnum = 0;
		b->original_sides = &map->brushsides[map->nummapbrushsides];
		b->numsides = 6;
		b->contents = CONTENTS_SOLID;
		map->nummapbrushsides += 6;

		DVector mins( -16, -16, -15040 ), maxs( 16, 16, -15008 );
		for ( int i = 0; i < 6; ++i )
		{
			int axis = i / 2;
			bool positive = ( i % 2 ) == 0;
			side_t *side = &b->original_sides[i];
			DVector normal( 0, 0, 0 );
			normal[axis] = positive ? 1.0 : -1.0;
			double dist = positive ? maxs[axis] : -mins[axis];
			side->planenum = map->FindFloatPlane( normal, dist );
			brush_texture_t &texture = map->side_brushtextures[side - map->brushsides];
			texture = brush_texture_t();
			V_strncpy( texture.name, "TOOLS/TOOLSBLACK", sizeof( texture.name ) );
			texture.UAxis = axis == 0 ? DVector( 0, 1, 0 ) : DVector( 1, 0, 0 );
			texture.VAxis = axis == 2 ? DVector( 0, -1, 0 ) : DVector( 0, 0, -1 );
			texture.shift[0] = texture.shift[1] = 0.0;
			texture.rotate = 0.0f;
			texture.textureWorldUnitsPerTexel[0] = texture.textureWorldUnitsPerTexel[1] = 0.25f;
			texture.lightmapWorldUnitsPerLuxel = 16.0f;
			int miptex = FindMiptex( texture.name );
			texture.flags = textureref[miptex].flags;
			side->contents = textureref[miptex].contents;
			side->surf = texture.flags;
			side->texinfo = TexinfoForBrushTexture( &map->mapplanes[side->planenum], &texture, DVector( 0, 0, 0 ) );
			side->pMapDisp = NULL;
			side->winding = NULL;
			side->original = NULL;
			side->bevel = false;
			side->visible = true;
			side->tested = false;
			side->next = NULL;
			side->id = -1;
			side->smoothingGroups = 0;
			side->m_bDynamicShadowsEnabled = true;
		}
		map->MakeBrushWindings( b );
		ClearBounds( map->map_mins, map->map_maxs );
		AddPointToBounds( b->mins, map->map_mins, map->map_maxs );
		AddPointToBounds( b->maxs, map->map_mins, map->map_maxs );
	}

	entity_t *AddEntity( const char *className )
	{
		if ( num_entities >= MAX_MAP_ENTITIES )
			Error( "gmxc: no room for a %s entity\n", className );
		entity_t *entity = &entities[num_entities++];
		memset( entity, 0, sizeof( *entity ) );
		SetKeyValue( entity, "classname", className );
		return entity;
	}

	std::string NearSource( const char *file )
	{
		if ( !*file || file[0] == '/' || file[0] == '\\' || ( file[0] && file[1] == ':' ) )
			return file;
		char folder[1024];
		V_strncpy( folder, source, sizeof( folder ) );
		V_StripFilename( folder );
		return std::string( folder ) + ( *folder ? "/" : "" ) + file;
	}

	bool ReadWholeFile( const std::string &path, std::vector<std::uint8_t> &out )
	{
		FILE *file = fopen( path.c_str(), "rb" );
		if ( !file )
			return false;
		fseek( file, 0, SEEK_END );
		long size = ftell( file );
		fseek( file, 0, SEEK_SET );
		out.resize( size > 0 ? (size_t)size : 0 );
		bool read = out.empty() || fread( out.data(), 1, out.size(), file ) == out.size();
		fclose( file );
		return read;
	}

	template <class T>
	T ReadAt( const std::vector<std::uint8_t> &bytes, size_t at )
	{
		T value;
		memcpy( &value, bytes.data() + at, sizeof( T ) );
		return value;
	}

	/// A GMXH heightmap: "GMXH", version 1, columns and rows, spacing, the first sample's x and y and the step's height,
	/// then int16 heights from the south row up, each row from the west
	void LoadHeightmap( const std::string &path, Ground &ground )
	{
		std::vector<std::uint8_t> bytes;
		if ( !ReadWholeFile( path, bytes ) )
			Error( "gmxc: can't read the heightmap %s\n", path.c_str() );
		if ( bytes.size() < 48 || ReadAt<std::uint32_t>( bytes, 0 ) != 0x48584d47 || ReadAt<std::uint32_t>( bytes, 4 ) != 1 )
			Error( "gmxc: %s isn't a version 1 GMXH heightmap\n", path.c_str() );
		ground.columns = ReadAt<std::uint32_t>( bytes, 8 );
		ground.rows = ReadAt<std::uint32_t>( bytes, 12 );
		ground.sourceSpacing = ReadAt<double>( bytes, 16 );
		ground.originX = ReadAt<double>( bytes, 24 );
		ground.originY = ReadAt<double>( bytes, 32 );
		ground.scale = ReadAt<double>( bytes, 40 );
		size_t samples = (size_t)ground.columns * ground.rows;
		if ( ground.columns < 2 || ground.rows < 2 || !( ground.sourceSpacing > 0.0 ) || bytes.size() != 48 + samples * 2 )
			Error( "gmxc: %s: its size doesn't match its header\n", path.c_str() );
		ground.heights.resize( samples );
		memcpy( ground.heights.data(), bytes.data() + 48, samples * 2 );
	}

	/// A GMXW blend map: "GMXW", version 1, columns and rows, spacing and the first sample's x and y, then four uint8
	/// weights a sample, the four textures of a four-way blend material
	void LoadBlendMap( const std::string &path, Ground &ground )
	{
		std::vector<std::uint8_t> bytes;
		if ( !ReadWholeFile( path, bytes ) )
			Error( "gmxc: can't read the blend map %s\n", path.c_str() );
		if ( bytes.size() < 40 || ReadAt<std::uint32_t>( bytes, 0 ) != 0x57584d47 || ReadAt<std::uint32_t>( bytes, 4 ) != 1 )
			Error( "gmxc: %s isn't a version 1 GMXW blend map\n", path.c_str() );
		ground.blendColumns = ReadAt<std::uint32_t>( bytes, 8 );
		ground.blendRows = ReadAt<std::uint32_t>( bytes, 12 );
		ground.blendSpacing = ReadAt<double>( bytes, 16 );
		ground.blendOriginX = ReadAt<double>( bytes, 24 );
		ground.blendOriginY = ReadAt<double>( bytes, 32 );
		size_t samples = (size_t)ground.blendColumns * ground.blendRows;
		if ( ground.blendColumns < 2 || ground.blendRows < 2 || !( ground.blendSpacing > 0.0 ) || bytes.size() != 40 + samples * 4 )
			Error( "gmxc: %s: its size doesn't match its header\n", path.c_str() );
		ground.weights.assign( bytes.begin() + 40, bytes.end() );
	}

	/// Bilinear between the samples around a point, the edge's past them
	double Bilinear( double x, double y, double originX, double originY, double spacing, std::uint32_t columns, std::uint32_t rows,
		const std::function<double( std::uint32_t, std::uint32_t )> &at )
	{
		double fx = std::min( std::max( ( x - originX ) / spacing, 0.0 ), (double)( columns - 1 ) );
		double fy = std::min( std::max( ( y - originY ) / spacing, 0.0 ), (double)( rows - 1 ) );
		std::uint32_t i = std::min( (std::uint32_t)fx, columns - 1 ), j = std::min( (std::uint32_t)fy, rows - 1 );
		std::uint32_t i1 = std::min( i + 1, columns - 1 ), j1 = std::min( j + 1, rows - 1 );
		double tx = fx - i, ty = fy - j;
		double bottom = at( i, j ) + ( at( i1, j ) - at( i, j ) ) * tx;
		double top = at( i, j1 ) + ( at( i1, j1 ) - at( i, j1 ) ) * tx;
		return bottom + ( top - bottom ) * ty;
	}

	/// Lightmapped_4WayBlend's layers from four shares: each of the top three covers its share of what's above it left
	void BlendLayers( const double shares[4], std::uint8_t out[3] )
	{
		double total = shares[0] + shares[1] + shares[2] + shares[3];
		out[0] = out[1] = out[2] = 0;
		if ( total <= 0.0 )
			return;
		double left = 1.0;
		for ( int k = 3; k >= 1; --k )
		{
			double share = shares[k] / total;
			double amount = left > 1e-9 ? std::min( std::max( share / left, 0.0 ), 1.0 ) : 0.0;
			out[k - 1] = (std::uint8_t)lround( amount * 255.0 );
			left -= share;
		}
	}

	void ReadSettings( entity_t *settings )
	{
		auto &builder = *g_Builder;
		const char *tileSize = ValueForKey( settings, "tilesize" );
		if ( *tileSize )
		{
			builder.tileSize = atof( tileSize );
			if ( !IsPowerOfTwo( builder.tileSize ) || builder.tileSize < 1024.0 )
				Error( "gmxc: gmx_map's tilesize %s isn't a power of two of 1024 or more\n", tileSize );
		}

		auto &ground = builder.ground;
		const char *kind = ValueForKey( settings, "ground" );
		if ( *kind )
		{
			ground.on = true;
			ground.material = ValueForKey( settings, "ground_material" );
			if ( ground.material.empty() )
				Error( "gmxc: gmx_map's ground needs a ground_material\n" );
			const char *spacing = ValueForKey( settings, "ground_spacing" );
			if ( *spacing )
				ground.spacing = atof( spacing );
			if ( !IsPowerOfTwo( ground.spacing ) || ground.spacing > builder.tileSize )
				Error( "gmxc: gmx_map's ground_spacing %g isn't a power of two up to the tile size\n", ground.spacing );
			const char *texelSize = ValueForKey( settings, "ground_texelsize" );
			if ( *texelSize )
				ground.texelSize = std::max( atof( texelSize ), 1.0 / 64.0 );
			if ( !stricmp( kind, "flat" ) )
			{
				ground.height = FloatForKey( settings, "ground_height" );
				const char *extent = ValueForKey( settings, "ground_extent" );
				if ( *extent )
					ground.extent = atof( extent );
			}
			else if ( !stricmp( kind, "heightmap" ) )
			{
				LoadHeightmap( NearSource( ValueForKey( settings, "ground_file" ) ), ground );
				const char *blend = ValueForKey( settings, "ground_blendfile" );
				if ( *blend )
					LoadBlendMap( NearSource( blend ), ground );
			}
			else
			{
				Error( "gmxc: gmx_map's ground is %s, not flat or heightmap\n", kind );
			}
		}

		const char *lighting = ValueForKey( settings, "lighting" );
		if ( *lighting && stricmp( lighting, "lightmapped" ) )
			Error( "gmxc: gmx_map's lighting is %s, not lightmapped\n", lighting );
		const char *worldGeneration = ValueForKey( settings, "worldgen" );
		if ( *worldGeneration && stricmp( worldGeneration, "vbsp" ) )
			Error( "gmxc: gmx_map's worldgen is %s, not vbsp\n", worldGeneration );
		const char *luxelSize = ValueForKey( settings, "ground_luxel_size" );
		if ( *luxelSize )
		{
			builder.groundLuxelSize = atof( luxelSize );
			if ( !IsPowerOfTwo( builder.groundLuxelSize ) || builder.groundLuxelSize > builder.tileSize )
				Error( "gmxc: gmx_map's ground_luxel_size %s isn't a power of two up to the tile size\n", luxelSize );
		}
		const char *compression = ValueForKey( settings, "light_compression" );
		if ( *compression && stricmp( compression, "lzma" ) )
			Error( "gmxc: gmx_map's light_compression is %s, not lzma\n", compression );

		builder.importMap = ValueForKey( settings, "import" );
		GetDVectorForKey( settings, "import_origin", builder.importOrigin );

		auto &sea = builder.sea;
		const char *seaMaterial = ValueForKey( settings, "sea_material" );
		if ( *seaMaterial )
		{
			sea.on = true;
			sea.material = seaMaterial;
			sea.underside = ValueForKey( settings, "sea_undersidematerial" );
			sea.surface = FloatForKey( settings, "sea_height" );
			const char *depth = ValueForKey( settings, "sea_depth" );
			if ( *depth )
				sea.depth = atof( depth );
		}
	}

	/// A ground sample's height in its heightmap's steps, as the heightfield stores it: at multiples of the spacing
	double GroundSteps( double x, double y )
	{
		const auto &ground = g_Builder->ground;
		if ( ground.heights.empty() )
			return 0.0;
		double steps = Bilinear( x, y, ground.originX, ground.originY, ground.sourceSpacing, ground.columns, ground.rows,
			[&]( std::uint32_t i, std::uint32_t j ) { return (double)ground.heights[(size_t)j * ground.columns + i]; } );
		return (double)lround( std::min( std::max( steps, -32768.0 ), 32767.0 ) );
	}

	/// The blend map's four weights at a point, 0 to 255
	void GroundShares( double x, double y, double shares[4] )
	{
		const auto &ground = g_Builder->ground;
		for ( int k = 0; k < 4; ++k )
		{
			shares[k] = Bilinear( x, y, ground.blendOriginX, ground.blendOriginY, ground.blendSpacing, ground.blendColumns, ground.blendRows,
				[&]( std::uint32_t a, std::uint32_t b ) { return (double)ground.weights[( (size_t)b * ground.blendColumns + a ) * 4 + k]; } );
		}
	}

	/// The columns the ground has
	void GroundTiles( int &firstX, int &lastX, int &firstY, int &lastY )
	{
		const auto &builder = *g_Builder;
		const auto &ground = builder.ground;
		double minX = -ground.extent, minY = -ground.extent, maxX = ground.extent, maxY = ground.extent;
		if ( !ground.heights.empty() )
		{
			minX = ground.originX;
			minY = ground.originY;
			maxX = ground.originX + ( ground.columns - 1 ) * ground.sourceSpacing;
			maxY = ground.originY + ( ground.rows - 1 ) * ground.sourceSpacing;
		}
		firstX = TileIndex( minX, builder.tileSize );
		lastX = TileIndex( maxX - 1e-6, builder.tileSize );
		firstY = TileIndex( minY, builder.tileSize );
		lastY = TileIndex( maxY - 1e-6, builder.tileSize );
	}

	void WriteGround( gmxmap::World &world, std::vector<gmxmap::Column> &columns, gmxmap::Bytes &data )
	{
		auto &builder = *g_Builder;
		const auto &ground = builder.ground;
		world.heightSpacing = ground.spacing;
		world.heightScale = 1.0;
		world.heightOffset = 0.0;
		world.samplesPerColumn = (std::uint32_t)( builder.tileSize / ground.spacing ) + 1;
		world.groundTexelSize = (float)ground.texelSize;
		if ( !ground.on )
			return;

		if ( !ground.heights.empty() )
			world.heightScale = ground.scale;
		else
			world.heightOffset = ground.height;
		auto material = MaterialOf( ground.material ).index;
		std::uint32_t n = world.samplesPerColumn;
		int firstX, lastX, firstY, lastY;
		GroundTiles( firstX, lastX, firstY, lastY );
		for ( int cy = firstY; cy <= lastY; ++cy )
		{
			for ( int cx = firstX; cx <= lastX; ++cx )
			{
				gmxmap::ColumnSamples samples;
				samples.heights.resize( (size_t)n * n );
				samples.blend.assign( (size_t)n * n * 3, 0 );
				samples.holes.assign( ( (size_t)n * n + 7 ) / 8, 0 );
				std::int16_t low = 32767, high = -32768;
				for ( std::uint32_t j = 0; j < n; ++j )
				{
					for ( std::uint32_t i = 0; i < n; ++i )
					{
						double x = cx * builder.tileSize + i * ground.spacing;
						double y = cy * builder.tileSize + j * ground.spacing;
						auto height = (std::int16_t)GroundSteps( x, y );
						size_t at = (size_t)j * n + i;
						samples.heights[at] = height;
						low = std::min( low, height );
						high = std::max( high, height );
						if ( !ground.weights.empty() )
						{
							double shares[4];
							GroundShares( x, y, shares );
							BlendLayers( shares, &samples.blend[at * 3] );
						}
					}
				}
				gmxmap::Column column{};
				column.index[0] = cx;
				column.index[1] = cy;
				column.material = material;
				column.heightMin = low;
				column.heightMax = high;
				column.dataOffset = data.size();
				gmxmap::WriteColumnSamples( samples, data );
				columns.push_back( column );
			}
		}
		Msg( "gmxc: ground of %d columns, %u samples a side each, %g units apart\n", (int)columns.size(), n, ground.spacing );
	}
	/// Entity lump text as each entity's keys and values, in order
	std::vector<std::vector<std::pair<std::string, std::string>>> ParseEntityText( const char *text, size_t length )
	{
		std::vector<std::vector<std::pair<std::string, std::string>>> out;
		size_t at = 0;
		auto skipSpace = [&]() {
			while ( at < length && ( isspace( (unsigned char)text[at] ) || !text[at] ) )
				++at;
		};
		auto quoted = [&]( std::string &value ) {
			skipSpace();
			if ( at >= length || text[at] != '"' )
				return false;
			size_t end = ++at;
			while ( end < length && text[end] != '"' )
				++end;
			value.assign( text + at, end - at );
			at = end + 1;
			return true;
		};
		for ( ;; )
		{
			skipSpace();
			if ( at >= length || text[at] != '{' )
				break;
			++at;
			auto &entity = out.emplace_back();
			for ( ;; )
			{
				skipSpace();
				if ( at < length && text[at] == '}' )
				{
					++at;
					break;
				}
				std::string key, value;
				if ( !quoted( key ) || !quoted( value ) )
					return out;
				entity.emplace_back( std::move( key ), std::move( value ) );
			}
		}
		return out;
	}

	/// Keeps a key the entity may have already, as outputs repeat theirs
	void AddKey( entity_t *entity, const std::string &key, const std::string &value )
	{
		epair_t *pair = (epair_t *)malloc( sizeof( epair_t ) );
		pair->key = copystring( key.c_str() );
		pair->value = copystring( value.c_str() );
		pair->next = entity->epairs;
		entity->epairs = pair;
	}

	/// The compiled map a gmx_map's import names: a .bsp path, near the .vmf when relative, or a map in the game's maps
	std::string ImportPath( const std::string &name )
	{
		if ( name.size() > 4 && !stricmp( name.c_str() + name.size() - 4, ".bsp" ) )
			return NearSource( name.c_str() );
		char full[MAX_PATH];
		std::string relative = "maps/" + name + ".bsp";
		if ( !g_pFullFileSystem->RelativePathToFullPath( relative.c_str(), "GAME", full, sizeof( full ) ) )
			Error( "gmxc: gmx_map's import %s isn't a map the game has\n", name.c_str() );
		return full;
	}

	/// The compiled map gmx_map's import names, moved by import_origin: its world brushes as pieces and faces, its
	/// displacements, overlays and static props, and its point entities, as this map's own. Its 3D skybox and brush
	/// entities are left out and its lighting is dropped. Its pakfile is searched for its materials and copied into this
	/// map's
	void ImportMap( entity_t *world )
	{
		auto &builder = *g_Builder;
		const DVector &offset = builder.importOrigin;
		auto path = ImportPath( builder.importMap );
		gmxbsp::Map bsp;
		std::string error;
		gmxbsp::LoadOptions options;
		options.skipUnwidened = true;
		if ( !gmxbsp::Load( path.c_str(), bsp, &error, options ) )
			Error( "gmxc: can't read %s: %s\n", path.c_str(), error.c_str() );
		g_pFullFileSystem->AddSearchPath( path.c_str(), "GAME", PATH_ADD_TO_HEAD );

		auto raw = [&]( int lump ) -> const gmxbsp::Bytes & { return bsp.stock[lump].data; };
		auto read32 = [&]( int lump, size_t index, size_t stride, size_t at ) {
			std::int32_t value = 0;
			const auto &data = raw( lump );
			if ( ( index + 1 ) * stride <= data.size() )
				memcpy( &value, data.data() + index * stride + at, 4 );
			return value;
		};

		gmxbsp::Bytes pak = raw( LUMP_PAKFILE );
		int packed = 0;
		if ( !pak.empty() )
		{
			IZip *zip = IZip::CreateZip();
			zip->ParseFromBuffer( pak.data(), (int)pak.size() );
			char name[MAX_PATH];
			int size = 0;
			for ( int id = zip->GetNextFilename( -1, name, sizeof( name ), size ); id != -1; id = zip->GetNextFilename( id, name, sizeof( name ), size ) )
			{
				CUtlBuffer buffer;
				if ( zip->ReadFileFromZip( name, false, buffer ) )
				{
					AddBufferToPak( GetPakFile(), name, buffer.Base(), buffer.TellPut(), false );
					++packed;
				}
			}
			IZip::ReleaseZip( zip );
		}

		auto textureName = [&]( int texinfo ) -> std::string {
			if ( texinfo < 0 || texinfo >= (int)bsp.texinfo.size() )
				return {};
			// dtexdata_t is 32 bytes, its name's string table index after the reflectivity
			int id = read32( LUMP_TEXDATA, (size_t)bsp.texinfo[texinfo].texdata, 32, 12 );
			int at = read32( LUMP_TEXDATA_STRING_TABLE, (size_t)id, 4, 0 );
			const auto &chars = raw( LUMP_TEXDATA_STRING_DATA );
			if ( at < 0 || (size_t)at >= chars.size() )
				return {};
			const char *start = (const char *)chars.data() + at;
			return std::string( start, strnlen( start, chars.size() - at ) );
		};
		auto faceTexture = [&]( int texinfo ) {
			FaceTexture out;
			const auto &info = bsp.texinfo[texinfo];
			out.name = textureName( texinfo );
			out.u = DVector( info.textureVecs[0][0], info.textureVecs[0][1], info.textureVecs[0][2] );
			out.v = DVector( info.textureVecs[1][0], info.textureVecs[1][1], info.textureVecs[1][2] );
			// texels stay where they were on the moved faces
			out.shiftU = info.textureVecs[0][3] - DotProduct( out.u, offset );
			out.shiftV = info.textureVecs[1][3] - DotProduct( out.v, offset );
			out.luxelU = DVector( info.lightmapVecs[0][0], info.lightmapVecs[0][1], info.lightmapVecs[0][2] );
			out.luxelV = DVector( info.lightmapVecs[1][0], info.lightmapVecs[1][1], info.lightmapVecs[1][2] );
			double perUnit = VectorLength( out.luxelU );
			out.luxelSize = perUnit > 0.0 ? 1.0 / perUnit : 16.0;
			VectorNormalize( out.luxelU );
			VectorNormalize( out.luxelV );
			return out;
		};
		auto drawn = [&]( int texinfo ) {
			return texinfo >= 0 && texinfo < (int)bsp.texinfo.size() && !( bsp.texinfo[texinfo].flags & UndrawnSurfaces ) && !textureName( texinfo ).empty();
		};
		const auto &text = raw( LUMP_ENTITIES );
		auto entities = ParseEntityText( (const char *)text.data(), text.size() );
		auto keyOf = []( const std::vector<std::pair<std::string, std::string>> &keys, const char *name ) -> std::string {
			for ( const auto &[key, value] : keys )
			{
				if ( key == name )
					return value;
			}
			return {};
		};

		// its 3D skybox: the empty leaves of the area sky_camera is in, as a box. GMX maps have none, and lit at load from
		// above it would shade the map under it
		DVector skyMins( 1e300, 1e300, 1e300 ), skyMaxs( -1e300, -1e300, -1e300 );
		for ( const auto &keys : entities )
		{
			double x = 0, y = 0, z = 0;
			if ( keyOf( keys, "classname" ) != "sky_camera" || sscanf( keyOf( keys, "origin" ).c_str(), "%lf %lf %lf", &x, &y, &z ) != 3 ||
				bsp.models.empty() )
				continue;
			int node = bsp.models[0].headnode;
			while ( node >= 0 )
			{
				const auto &plane = bsp.planes[bsp.nodes[node].planenum];
				double side = plane.normal[0] * x + plane.normal[1] * y + plane.normal[2] * z - plane.dist;
				node = bsp.nodes[node].children[side >= 0.0 ? 0 : 1];
			}
			int area = bsp.leafs[-1 - node].area;
			if ( area <= 0 )
				continue;
			for ( const auto &leaf : bsp.leafs )
			{
				if ( leaf.area != area || ( leaf.contents & CONTENTS_SOLID ) )
					continue;
				for ( int axis = 0; axis < 3; ++axis )
				{
					skyMins[axis] = std::min( skyMins[axis], leaf.mins[axis] );
					skyMaxs[axis] = std::max( skyMaxs[axis], leaf.maxs[axis] );
				}
			}
		}
		// in the imported map's coordinates
		auto inSky = [&]( const DVector &point ) {
			for ( int axis = 0; axis < 3; ++axis )
			{
				if ( point[axis] < skyMins[axis] || point[axis] > skyMaxs[axis] )
					return false;
			}
			return true;
		};
		int skyContent = 0;

		auto facePoints = [&]( const gmxbsp::Face &face ) {
			std::vector<DVector> points;
			for ( int e = 0; e < face.numedges; ++e )
			{
				int edge = read32( LUMP_SURFEDGES, (size_t)( face.firstedge + e ), 4, 0 );
				int vertex = edge < 0 ? bsp.edges[-edge].v[1] : bsp.edges[edge].v[0];
				const double *p = bsp.vertexes[vertex].point;
				points.push_back( DVector( p[0], p[1], p[2] ) + offset );
			}
			return points;
		};

		// the world's brushes are the ones in its model's leaves
		const auto &brushLump = raw( LUMP_BRUSHES );
		size_t brushCount = brushLump.size() / 12;
		std::vector<char> inWorld( brushCount, 0 );
		std::vector<int> stack{ bsp.models.empty() ? -1 : bsp.models[0].headnode };
		while ( !stack.empty() && !bsp.models.empty() )
		{
			int node = stack.back();
			stack.pop_back();
			if ( node < 0 )
			{
				const auto &leaf = bsp.leafs[-1 - node];
				for ( std::uint32_t k = 0; k < leaf.numleafbrushes; ++k )
				{
					auto brush = bsp.leafBrushes[leaf.firstleafbrush + k];
					if ( brush < brushCount )
						inWorld[brush] = 1;
				}
				continue;
			}
			stack.push_back( bsp.nodes[node].children[0] );
			stack.push_back( bsp.nodes[node].children[1] );
		}
		int brushes = 0;
		for ( size_t b = 0; b < brushCount; ++b )
		{
			int firstSide = read32( LUMP_BRUSHES, b, 12, 0 ), sideCount = read32( LUMP_BRUSHES, b, 12, 4 );
			int contents = read32( LUMP_BRUSHES, b, 12, 8 );
			if ( !inWorld[b] || !( contents & PieceContents ) || sideCount <= 0 )
				continue;
			std::vector<SideInput> sides( sideCount );
			for ( int i = 0; i < sideCount; ++i )
			{
				const auto &side = bsp.brushSides[firstSide + i];
				const auto &plane = bsp.planes[side.planenum];
				auto &in = sides[i];
				in.normal = DVector( plane.normal[0], plane.normal[1], plane.normal[2] );
				in.dist = plane.dist + DotProduct( in.normal, offset );
				in.bevel = side.bevel != 0;
				if ( side.texinfo >= 0 && side.texinfo < (int)bsp.texinfo.size() )
					in.texture = faceTexture( side.texinfo );
				in.drawn = !in.bevel && drawn( side.texinfo );
			}
			DVector mins( 1e300, 1e300, 1e300 ), maxs( -1e300, -1e300, -1e300 );
			for ( int i = 0; i < sideCount; ++i )
			{
				auto &in = sides[i];
				if ( in.bevel )
					continue;
				winding_t *w = BaseWindingForPlane( in.normal, in.dist );
				for ( int j = 0; j < sideCount && w; ++j )
				{
					if ( j != i && !sides[j].bevel )
						ChopWindingInPlace( &w, sides[j].normal * -1.0, -sides[j].dist, 0 );
				}
				if ( !w )
					continue;
				in.points.assign( w->p, w->p + w->numpoints );
				FreeWinding( w );
				for ( const auto &p : in.points )
				{
					for ( int axis = 0; axis < 3; ++axis )
					{
						mins[axis] = std::min( mins[axis], p[axis] );
						maxs[axis] = std::max( maxs[axis], p[axis] );
					}
				}
				in.drawn = in.drawn && in.points.size() >= 3;
			}
			if ( mins.x > maxs.x )
				continue;
			if ( inSky( ( mins + maxs ) * 0.5 - offset ) )
			{
				++skyContent;
				continue;
			}
			AddBrush( sides, contents, mins, maxs );
			++brushes;
		}

		int displacements = builder.displacements;
		const auto &dispVerts = raw( LUMP_DISP_VERTS );
		static Vector vectors[MAX_DISPVERTS];
		static float dists[MAX_DISPVERTS];
		static float alphas[MAX_DISPVERTS];
		const auto &model = bsp.models.empty() ? gmxbsp::Model{} : bsp.models[0];
		for ( int f = model.firstface; f < model.firstface + model.numfaces; ++f )
		{
			const auto &face = bsp.faces[f];
			if ( face.dispinfo < 0 || face.numedges != 4 || !drawn( face.texinfo ) )
				continue;
			const auto &d = bsp.dispInfo[face.dispinfo];
			int size = ( ( 1 << d.power ) + 1 ) * ( ( 1 << d.power ) + 1 );
			// CDispVert: a direction, a distance and an alpha
			if ( d.dispVertStart < 0 || ( (size_t)d.dispVertStart + size ) * 20 > dispVerts.size() )
				continue;
			for ( int j = 0; j < size; ++j )
			{
				float vert[5];
				memcpy( vert, dispVerts.data() + ( (size_t)d.dispVertStart + j ) * 20, sizeof( vert ) );
				vectors[j].Init( vert[0], vert[1], vert[2] );
				dists[j] = vert[3];
				alphas[j] = vert[4];
			}
			auto points = facePoints( face );
			if ( inSky( ( points[0] + points[1] + points[2] + points[3] ) * 0.25 - offset ) )
			{
				++skyContent;
				continue;
			}
			DisplacementInput in;
			for ( int i = 0; i < 4; ++i )
				in.corners[i] = points[i];
			in.start = DVector( d.startPosition[0], d.startPosition[1], d.startPosition[2] ) + offset;
			in.texture = faceTexture( face.texinfo );
			in.contents = d.contents;
			in.power = d.power;
			in.minTess = d.minTess;
			in.smoothingAngle = d.smoothingAngle;
			in.vectors = vectors;
			in.dists = dists;
			in.alphas = alphas;
			AddDisplacement( in );
		}
		displacements = builder.displacements - displacements;

		int overlays = 0, overlaysLeftOut = 0;
		for ( const auto &overlay : bsp.overlays )
		{
			if ( inSky( DVector( overlay.origin[0], overlay.origin[1], overlay.origin[2] ) ) )
			{
				++skyContent;
				continue;
			}
			OverlayShape shape;
			shape.material = textureName( overlay.texInfo );
			shape.origin = DVector( overlay.origin[0], overlay.origin[1], overlay.origin[2] ) + offset;
			for ( int i = 0; i < 4; ++i )
				shape.quad[i] = { overlay.uvPoints[i][0], overlay.uvPoints[i][1] };
			shape.startU = overlay.u[0];
			shape.endU = overlay.u[1];
			shape.startV = overlay.v[0];
			shape.endV = overlay.v[1];
			// vbsp keeps the basis's u in the corners' unused z, and whether v is flipped in the last one's
			shape.u = DVector( overlay.uvPoints[0][2], overlay.uvPoints[1][2], overlay.uvPoints[2][2] );
			shape.normal = DVector( overlay.basisNormal[0], overlay.basisNormal[1], overlay.basisNormal[2] );
			shape.v = CrossProduct( shape.normal, shape.u );
			if ( overlay.uvPoints[3][2] == 1.0f )
				shape.v = shape.v * -1.0;
			std::vector<FaceTarget> targets;
			int faceCount = (int)( overlay.faceCountAndRenderOrder & 0x3FFF );
			for ( int i = 0; i < faceCount && i < 64; ++i )
			{
				int f = overlay.faces[i];
				if ( f < 0 || f >= (int)bsp.faces.size() )
					continue;
				const auto &face = bsp.faces[f];
				if ( face.dispinfo >= 0 || face.texinfo < 0 || face.texinfo >= (int)bsp.texinfo.size() )
					continue;
				FaceTarget target;
				target.points = facePoints( face );
				const auto &plane = bsp.planes[face.planenum];
				target.normal = DVector( plane.normal[0], plane.normal[1], plane.normal[2] );
				target.dist = plane.dist;
				if ( face.side )
				{
					target.normal = target.normal * -1.0;
					target.dist = -target.dist;
				}
				target.dist += DotProduct( target.normal, offset );
				target.texture = faceTexture( face.texinfo );
				targets.push_back( std::move( target ) );
			}
			std::vector<const FaceTarget *> faces;
			for ( const auto &target : targets )
				faces.push_back( &target );
			++( AddOverlay( shape, faces ) ? overlays : overlaysLeftOut );
		}
		builder.overlays += overlays;
		builder.removedOverlays += overlaysLeftOut + (int)bsp.waterOverlays.size();

		const auto &props = bsp.staticProps;
		int propCount = 0;
		for ( const auto &prop : props.props )
		{
			if ( prop.propType >= props.names.size() )
				continue;
			if ( inSky( DVector( prop.origin[0], prop.origin[1], prop.origin[2] ) ) )
			{
				++skyContent;
				continue;
			}
			const auto &name = props.names[prop.propType];
			std::string path( name.data(), strnlen( name.data(), name.size() ) );
			AddInstance( NormalizedPath( path.c_str() ), DVector( prop.origin[0], prop.origin[1], prop.origin[2] ) + offset,
				QAngle( prop.angles[0], prop.angles[1], prop.angles[2] ), prop.uniformScale, prop.skin, prop.solid != 0,
				!( prop.flags & STATIC_PROP_NO_SHADOW ), !( prop.flags & STATIC_PROP_NO_PER_VERTEX_LIGHTING ), prop.fadeMinDist, prop.fadeMaxDist );
			++propCount;
		}

		int entityCount = 0, brushEntities = 0;
		for ( const auto &keys : entities )
		{
			std::string className, model;
			for ( const auto &[key, value] : keys )
			{
				if ( key == "classname" )
					className = value;
				else if ( key == "model" )
					model = value;
			}
			if ( className == "worldspawn" )
			{
				// the .vmf's own worldspawn keys win
				for ( const auto &[key, value] : keys )
				{
					if ( !*ValueForKey( world, const_cast<char *>( key.c_str() ) ) )
						SetKeyValue( world, key.c_str(), value.c_str() );
				}
				continue;
			}
			if ( className.empty() || className == "sky_camera" )
				continue;
			double x = 0, y = 0, z = 0;
			// the skybox's room also holds the map's fog, sun, sky paint and logic, kept wherever they are. What's seen there
			// and its lamps go
			bool shown = !model.empty() || className == "light" || className == "light_spot" || className == "light_dynamic";
			if ( shown && sscanf( keyOf( keys, "origin" ).c_str(), "%lf %lf %lf", &x, &y, &z ) == 3 && inSky( DVector( x, y, z ) ) )
			{
				++skyContent;
				continue;
			}
			// a brush entity's model is one of the map's own, which this map doesn't have
			if ( !model.empty() && model[0] == '*' )
			{
				++brushEntities;
				continue;
			}
			entity_t *entity = AddEntity( className.c_str() );
			for ( auto pair = keys.rbegin(); pair != keys.rend(); ++pair )
			{
				if ( pair->first == "classname" )
					continue;
				std::string value = pair->second;
				if ( pair->first == "origin" )
				{
					double x = 0, y = 0, z = 0;
					if ( sscanf( value.c_str(), "%lf %lf %lf", &x, &y, &z ) == 3 )
					{
						char moved[128];
						sprintf( moved, "%.17g %.17g %.17g", x + offset.x, y + offset.y, z + offset.z );
						value = moved;
					}
				}
				AddKey( entity, pair->first, value );
			}
			++entityCount;
		}

		Msg( "gmxc: imported %s: %d brushes, %d displacements, %d overlays, %d props, %d entities, %d files\n", path.c_str(), brushes,
			displacements, overlays, propCount, entityCount, packed );
		if ( skyContent )
			Warning( "gmxc: %s's 3D skybox left out: %d brushes, displacements, overlays, props and entities\n", path.c_str(), skyContent );
		if ( brushEntities )
			Warning( "gmxc: %d of %s's brush entities left out\n", brushEntities, path.c_str() );
	}

	/// Luxel axes as vbsp's texture axes go: the world axes nearest a face's plane, the floor's first
	void LuxelAxes( const DVector &normal, DVector &u, DVector &v )
	{
		double x = fabs( normal.x ), y = fabs( normal.y ), z = fabs( normal.z );
		if ( z >= x && z >= y )
		{
			u = DVector( 1, 0, 0 );
			v = DVector( 0, -1, 0 );
		}
		else if ( x >= y )
		{
			u = DVector( 0, 1, 0 );
			v = DVector( 0, 0, -1 );
		}
		else
		{
			u = DVector( 1, 0, 0 );
			v = DVector( 0, 0, -1 );
		}
	}

	/// LuxelAxes, but a floor's turned about the vertical to the smallest rectangle around its points seen from above,
	/// when that's clearly smaller. A road running across the world's axes gets a lightmap along it
	void TightLuxelAxes( const DVector &normal, const std::vector<DVector> &points, DVector &u, DVector &v )
	{
		LuxelAxes( normal, u, v );
		if ( !( fabs( normal.z ) >= fabs( normal.x ) && fabs( normal.z ) >= fabs( normal.y ) ) || points.size() < 3 )
			return;
		// the convex hull seen from above, by the monotone chain
		std::vector<std::array<double, 2>> flat;
		for ( const auto &p : points )
			flat.push_back( { p.x, p.y } );
		std::sort( flat.begin(), flat.end() );
		flat.erase( std::unique( flat.begin(), flat.end() ), flat.end() );
		if ( flat.size() < 3 )
			return;
		auto turn = []( const std::array<double, 2> &o, const std::array<double, 2> &a, const std::array<double, 2> &b ) {
			return ( a[0] - o[0] ) * ( b[1] - o[1] ) - ( a[1] - o[1] ) * ( b[0] - o[0] );
		};
		std::vector<std::array<double, 2>> hull( flat.size() * 2 );
		std::size_t k = 0;
		for ( std::size_t i = 0; i < flat.size(); ++i )
		{
			while ( k >= 2 && turn( hull[k - 2], hull[k - 1], flat[i] ) <= 0.0 )
				--k;
			hull[k++] = flat[i];
		}
		for ( std::size_t i = flat.size() - 1, lower = k + 1; i-- > 0; )
		{
			while ( k >= lower && turn( hull[k - 2], hull[k - 1], flat[i] ) <= 0.0 )
				--k;
			hull[k++] = flat[i];
		}
		hull.resize( k - 1 );

		auto area = [&]( double angle ) {
			double c = cos( angle ), s = sin( angle );
			double low[2] = { 1e300, 1e300 }, high[2] = { -1e300, -1e300 };
			for ( const auto &p : hull )
			{
				double at[2] = { p[0] * c + p[1] * s, p[0] * s - p[1] * c };
				for ( int axis = 0; axis < 2; ++axis )
				{
					low[axis] = std::min( low[axis], at[axis] );
					high[axis] = std::max( high[axis], at[axis] );
				}
			}
			return ( high[0] - low[0] ) * ( high[1] - low[1] );
		};
		double straight = area( 0.0 ), best = straight, bestAngle = 0.0;
		for ( std::size_t i = 0; i < hull.size(); ++i )
		{
			const auto &a = hull[i], &b = hull[( i + 1 ) % hull.size()];
			double angle = atan2( b[1] - a[1], b[0] - a[0] );
			double turned = area( angle );
			if ( turned < best )
			{
				best = turned;
				bestAngle = angle;
			}
		}
		if ( best > straight * 0.9 )
			return;
		u = DVector( cos( bestAngle ), sin( bestAngle ), 0.0 );
		v = DVector( sin( bestAngle ), -cos( bestAngle ), 0.0 );
	}

	/// A gmx_layer's triangles as faces in their tiles' colliding meshes: the triangles that touch, share a material and lie
	/// in one plane are a face, with a lightmap of its own in the mesh's chart
	void AddLayerMesh( const gmxc::LayerOutput &out, const LayerStorage &storage )
	{
		size_t count = out.triangles.size();
		auto at = [&]( std::uint32_t vertex ) {
			const double *p = out.vertices[vertex].position;
			return DVector( p[0], p[1], p[2] );
		};
		std::vector<DVector> normals( count );
		std::vector<double> dists( count );
		std::vector<bool> kept( count );
		std::vector<std::uint32_t> parent( count );
		std::vector<std::vector<std::uint32_t>> touching( out.vertices.size() );
		for ( size_t t = 0; t < count; ++t )
		{
			const auto &triangle = out.triangles[t];
			parent[t] = (std::uint32_t)t;
			if ( triangle.material >= out.materials.size() )
				continue;
			DVector a = at( triangle.vertices[0] ), b = at( triangle.vertices[1] ), c = at( triangle.vertices[2] );
			// clockwise seen from the front
			DVector normal = CrossProduct( c - a, b - a );
			double length = VectorLength( normal );
			if ( length < 1e-6 )
				continue;
			normals[t] = normal * ( 1.0 / length );
			dists[t] = DotProduct( normals[t], a );
			kept[t] = true;
			for ( auto vertex : triangle.vertices )
				touching[vertex].push_back( (std::uint32_t)t );
		}
		auto root = [&]( std::uint32_t t ) {
			while ( parent[t] != t )
				t = parent[t] = parent[parent[t]];
			return t;
		};
		for ( const auto &around : touching )
		{
			for ( size_t i = 0; i < around.size(); ++i )
			{
				for ( size_t j = i + 1; j < around.size(); ++j )
				{
					auto p = around[i], q = around[j];
					if ( out.triangles[p].material == out.triangles[q].material && DotProduct( normals[p], normals[q] ) > 0.9999 &&
						fabs( dists[p] - dists[q] ) < 0.05 )
						parent[root( p )] = root( q );
				}
			}
		}
		std::map<std::uint32_t, std::vector<std::uint32_t>> faces;
		for ( size_t t = 0; t < count; ++t )
		{
			if ( kept[t] )
				faces[root( (std::uint32_t)t )].push_back( (std::uint32_t)t );
		}

		for ( const auto &entry : faces )
		{
			const auto &triangles = entry.second;
			std::map<std::uint32_t, std::uint32_t> local;
			std::vector<std::uint32_t> order;
			std::vector<DVector> points;
			DVector mins( 1e300, 1e300, 1e300 ), maxs( -1e300, -1e300, -1e300 );
			double lowU = 1e300, lowV = 1e300;
			for ( auto t : triangles )
			{
				for ( auto vertex : out.triangles[t].vertices )
				{
					if ( local.count( vertex ) )
						continue;
					local[vertex] = (std::uint32_t)points.size();
					order.push_back( vertex );
					points.push_back( at( vertex ) );
					AddPointToBounds( points.back(), mins, maxs );
					lowU = std::min( lowU, out.vertices[vertex].texel[0] );
					lowV = std::min( lowV, out.vertices[vertex].texel[1] );
				}
			}
			auto &tile = TileAt( ( mins + maxs ) * 0.5 );
			const auto &name = out.materials[out.triangles[triangles[0]].material];
			const auto &material = MaterialOf( name );
			auto &mesh = tile.meshes[material.index | LayerMesh];
			const DVector &front = normals[triangles[0]];
			FaceTexture texture;
			texture.name = name;
			TightLuxelAxes( front, points, texture.luxelU, texture.luxelV );
			texture.luxelSize = storage.luxelSize;
			auto luxels = PlaceLuxels( mesh, texture, points.data(), (int)points.size() );
			double originU = TextureOrigin( lowU, material.width );
			double originV = TextureOrigin( lowV, material.height );
			auto normal = gmxmap::PackNormal( (float)front.x, (float)front.y, (float)front.z );
			auto base = (std::uint32_t)mesh.vertices.size();
			for ( size_t i = 0; i < points.size(); ++i )
			{
				const DVector &p = points[i];
				gmxmap::Vertex vertex{};
				for ( int axis = 0; axis < 3; ++axis )
					vertex.position[axis] = (float)( p[axis] - tile.corner[axis] );
				vertex.normal = normal;
				vertex.uv[0] = (float)( out.vertices[order[i]].texel[0] - originU );
				vertex.uv[1] = (float)( out.vertices[order[i]].texel[1] - originV );
				luxels.Set( vertex, p );
				vertex.colour = 0xFFFFFFFFu;
				mesh.vertices.push_back( vertex );
				tile.Add( p );
			}
			for ( auto t : triangles )
			{
				for ( auto vertex : out.triangles[t].vertices )
					mesh.indices.push_back( base + local[vertex] );
			}
			tile.solid = true;
			g_Builder->layerTriangles += (int)triangles.size();
		}
	}

	void AddLayerProps( const gmxc::LayerOutput &out, const LayerStorage &storage )
	{
		for ( const auto &prop : out.props )
		{
			float fadeMin = prop.fadeMin < 0.0f ? prop.fadeMax : prop.fadeMin;
			AddInstance( NormalizedPath( prop.model.c_str() ), DVector( prop.origin[0], prop.origin[1], prop.origin[2] ),
				QAngle( prop.angles[0], prop.angles[1], prop.angles[2] ), prop.scale, prop.skin, storage.solid, storage.castsShadows,
				storage.vertexLit, fadeMin, prop.fadeMax );
			++g_Builder->layerProps;
		}
	}

	/// A gmx_layer's keys, taken out of the stub
	void CollectLayer( entity_t *entity )
	{
		auto &builder = *g_Builder;
		gmxc::LayerSettings settings;
		for ( epair_t *pair = entity->epairs; pair; pair = pair->next )
		{
			if ( stricmp( pair->key, "classname" ) && stricmp( pair->key, "origin" ) )
				settings.keys.emplace_back( pair->key, pair->value );
		}
		LayerStorage storage;
		storage.name = ValueForKey( entity, "name" );
		const char *luxelSize = ValueForKey( entity, "luxelsize" );
		if ( *luxelSize )
			storage.luxelSize = std::max( atof( luxelSize ), 1.0 );
		storage.solid = IntForKeyWithDefault( entity, "solid", 6 ) != 0;
		storage.castsShadows = !IntForKey( entity, "disableshadows" );
		storage.vertexLit = !IntForKey( entity, "disablevertexlighting" );
		builder.layers.push_back( settings );
		builder.layerStorage.push_back( storage );
		entity->epairs = NULL;
	}

	/// The gmx_layers over the ground, their meshes and props into the tiles
	void RunLayers()
	{
		auto &builder = *g_Builder;
		if ( builder.layers.empty() )
			return;
		const auto &ground = builder.ground;
		gmxc::GroundSource source;
		source.on = ground.on;
		if ( ground.on )
		{
			int firstX, lastX, firstY, lastY;
			GroundTiles( firstX, lastX, firstY, lastY );
			source.material = ground.material;
			source.spacing = ground.spacing;
			source.minX = firstX * builder.tileSize;
			source.minY = firstY * builder.tileSize;
			source.maxX = ( lastX + 1 ) * builder.tileSize;
			source.maxY = ( lastY + 1 ) * builder.tileSize;
			double scale = ground.heights.empty() ? 1.0 : ground.scale;
			double offset = ground.heights.empty() ? ground.height : 0.0;
			source.low = source.high = offset;
			if ( !ground.heights.empty() )
			{
				auto range = std::minmax_element( ground.heights.begin(), ground.heights.end() );
				source.low = *range.first * scale;
				source.high = *range.second * scale;
			}
			source.heightAt = [scale, offset]( double x, double y ) { return GroundSteps( x, y ) * scale + offset; };
			if ( !ground.weights.empty() )
			{
				source.blendAt = []( double x, double y, std::uint8_t shares[4] ) {
					double weights[4];
					GroundShares( x, y, weights );
					for ( int k = 0; k < 4; ++k )
						shares[k] = (std::uint8_t)std::clamp( (int)lround( weights[k] ), 0, 255 );
				};
			}
		}
		double start = Plat_FloatTime();
		auto error = gmxc::RunLayers( builder.layers, source, builder.tileSize, 0,
			[]( const std::string &name, std::vector<std::uint8_t> &out ) { return ReadWholeFile( NearSource( name.c_str() ), out ); },
			[&]( const gmxc::LayerOutput &out ) {
				const auto &storage = builder.layerStorage[out.layer];
				AddLayerMesh( out, storage );
				AddLayerProps( out, storage );
			} );
		if ( !error.empty() )
			Error( "gmxc: %s\n", error.c_str() );
		Msg( "gmxc: %d layers made %d triangles and %d props in %.1f s\n", (int)builder.layers.size(), builder.layerTriangles,
			builder.layerProps, Plat_FloatTime() - start );
	}
}

void GmxcWorldBounds( DVector &mins, DVector &maxs )
{
	auto &builder = *g_Builder;
	ClearBounds( mins, maxs );
	for ( const auto &entry : builder.tiles )
	{
		const auto &tile = entry.second;
		if ( tile.mins[0] > tile.maxs[0] )
			continue;
		AddPointToBounds( DVector( tile.mins[0], tile.mins[1], tile.mins[2] ), mins, maxs );
		AddPointToBounds( DVector( tile.maxs[0], tile.maxs[1], tile.maxs[2] ), mins, maxs );
	}
	const auto &ground = builder.ground;
	if ( ground.on && ground.heights.empty() )
	{
		AddPointToBounds( DVector( -ground.extent, -ground.extent, ground.height ), mins, maxs );
		AddPointToBounds( DVector( ground.extent, ground.extent, ground.height ), mins, maxs );
	}
	else if ( ground.on )
	{
		auto [low, high] = std::minmax_element( ground.heights.begin(), ground.heights.end() );
		AddPointToBounds( DVector( ground.originX, ground.originY, *low * ground.scale ), mins, maxs );
		AddPointToBounds( DVector( ground.originX + ( ground.columns - 1 ) * ground.sourceSpacing,
			ground.originY + ( ground.rows - 1 ) * ground.sourceSpacing, *high * ground.scale ), mins, maxs );
	}
	if ( mins.x > maxs.x )
		mins = maxs = DVector( 0, 0, 0 );
}

void GmxcCollect()
{
	AddBufferToPak( GetPakFile(), ( std::string( "materials/" ) + LodFlatMaterial + ".vmt" ).c_str(), (void *)LodFlatVmt, (int)strlen( LodFlatVmt ), true );
	g_Builder = new Builder();
	auto &builder = *g_Builder;

	entity_t *settings = NULL;
	bool guarded = false;
	for ( int i = 0; i < num_entities; ++i )
	{
		const char *className = ValueForKey( &entities[i], "classname" );
		if ( !strcmp( className, gmxmap::MapEntity ) )
			settings = &entities[i];
		if ( !strcmp( className, "lua_run" ) && !strcmp( ValueForKey( &entities[i], "targetname" ), "gmx_guard" ) )
			guarded = true;
	}
	if ( !settings )
		settings = AddEntity( gmxmap::MapEntity );
	ReadSettings( settings );

	entity_t *world = &entities[0];
	for ( int i = 0; i < world->numbrushes; ++i )
		CollectBrush( &g_MainMap->mapbrushes[world->firstbrush + i] );
	// vbsp keeps a displacement's brush out of the world, and its displacement here
	for ( int i = 0; i < nummapdispinfo; ++i )
	{
		if ( mapdispinfo[i].entitynum == 0 )
			CollectDisplacement( mapdispinfo[i] );
	}
	if ( !builder.importMap.empty() )
		ImportMap( world );
	// they're the GMX map's: the stub keeps none
	nummapdispinfo = 0;
	for ( int i = 0; i < g_aMapOverlays.Count(); ++i )
		++( CollectOverlay( g_aMapOverlays[i] ) ? builder.overlays : builder.removedOverlays );
	g_aMapOverlays.Purge();
	// overlays on water's edges
	builder.removedOverlays += g_aMapWaterOverlays.Count();
	g_aMapWaterOverlays.Purge();

	int props = 0;
	for ( int i = 0; i < num_entities; ++i )
	{
		entity_t *entity = &entities[i];
		const char *className = ValueForKey( entity, "classname" );
		if ( !strcmp( className, "prop_static" ) )
		{
			CollectStaticProp( entity );
			entity->epairs = NULL;
			++props;
		}
		// named overlays' handles, to overlays the stub doesn't have
		else if ( !strcmp( className, "info_overlay_accessor" ) )
			entity->epairs = NULL;
		else if ( !strcmp( className, "gmx_layer" ) )
			CollectLayer( entity );
	}
	RunLayers();
	MakeStubBrush( world );
	g_MainMap->entities[0] = *world;
	for ( auto *lighting : { &dlightdataLDR, &dlightdataHDR } )
	{
		lighting->SetCount( 4 );
		memset( lighting->Base(), 0, 4 );
	}

	if ( !guarded )
	{
		entity_t *guard = AddEntity( "lua_run" );
		SetKeyValue( guard, "targetname", "gmx_guard" );
		SetKeyValue( guard, "spawnflags", "1" );
		SetKeyValue( guard, "Code", GuardCode );
	}

	Msg( "gmxc: %d pieces, %d displacements, %d overlays, %d props in %d tiles of %g units\n", (int)builder.hulls.size(),
		builder.displacements, builder.overlays, props, (int)builder.tiles.size(), builder.tileSize );
	if ( builder.removedOverlays )
		Warning( "gmxc: %d overlays left out\n", builder.removedOverlays );
}

namespace
{
	/// A mesh build's records: split for 16 bit indices when drawn, each with its own chart of the faces it has. key: its
	/// tile's key for it, its material and kind
	void WriteMesh( std::uint32_t key, const MeshBuild &mesh, std::vector<gmxmap::Mesh> &meshes, std::vector<gmxmap::Vertex> &vertices,
		std::vector<std::uint32_t> &indices, std::uint32_t flags = 0 )
	{
		const auto &builder = *g_Builder;
		size_t triangle = 0;
		while ( triangle * 3 < mesh.indices.size() )
		{
			gmxmap::Mesh record{};
			record.material = key & ~( DisplacementMesh | OverlayMesh | LayerMesh );
			record.vertexFirst = (std::uint32_t)vertices.size();
			record.indexFirst = (std::uint32_t)indices.size();
			const auto &info = builder.materials[record.material];
			record.flags = gmxmap::MeshLightmapped | flags;
			if ( key & ( DisplacementMesh | LayerMesh ) )
				record.flags |= gmxmap::MeshCollides;
			if ( key & OverlayMesh )
				record.flags |= gmxmap::MeshNoShadow;
			record.luxelSize = mesh.luxelSize;
			if ( info.flags & gmxmap::MaterialTranslucent )
				record.flags |= gmxmap::MeshTranslucent;
			std::map<std::uint32_t, std::uint32_t> remap;
			for ( ; triangle * 3 < mesh.indices.size(); ++triangle )
			{
				if ( remap.size() + 3 > 65535 )
					break;
				for ( int k = 0; k < 3; ++k )
				{
					auto from = mesh.indices[triangle * 3 + k];
					auto found = remap.find( from );
					if ( found == remap.end() )
					{
						found = remap.emplace( from, (std::uint32_t)( vertices.size() - record.vertexFirst ) ).first;
						vertices.push_back( mesh.vertices[from] );
					}
					indices.push_back( found->second );
				}
			}
			record.vertexCount = (std::uint32_t)vertices.size() - record.vertexFirst;
			record.indexCount = (std::uint32_t)indices.size() - record.indexFirst;

			// its own chart, of the faces it has
			std::vector<std::size_t> faces;
			for ( const auto &[from, to] : remap )
			{
				if ( !mesh.faces.empty() )
					faces.push_back( mesh.FaceOf( from ) );
			}
			std::sort( faces.begin(), faces.end() );
			faces.erase( std::unique( faces.begin(), faces.end() ), faces.end() );
			std::vector<std::array<int, 2>> corners;
			int width = 0, height = 0;
			PackChart( mesh, faces, corners, width, height );
			for ( const auto &[from, to] : remap )
			{
				if ( faces.empty() )
					break;
				auto face = std::lower_bound( faces.begin(), faces.end(), mesh.FaceOf( from ) ) - faces.begin();
				auto &vertex = vertices[record.vertexFirst + to];
				vertex.luxel[0] += (float)corners[face][0];
				vertex.luxel[1] += (float)corners[face][1];
			}
			record.chartWidth = (std::uint16_t)std::min( width, 65535 );
			record.chartHeight = (std::uint16_t)std::min( height, 65535 );
			meshes.push_back( record );
		}
	}

	// ---- LOD: a tree over the tiles, a node 2^level tiles on a side, each node's content its children's simplified

	/// A node's simplification moves its surface at most its width times this
	const double LodErrorShare = 1.0 / 1024.0;
	/// A unit this far off is a pixel across a 90 degree view 1920 pixels wide
	const double LodPixelDistance = 960.0;
	/// A node's luxels are its width over this apart, and stay under LodLuxelPixels pixels where it's drawn
	const double LodLuxelsAcross = 128.0;
	const double LodLuxelPixels = 8.0;
	/// Triangles facing within this of a face's first one join its lightmap
	const double LodFaceNormalDot = 0.95;
	/// From this level up, a node's meshes are drawn in their materials' average colours, all in one white material: by
	/// then a texture's detail, as windows, is under a pixel
	const int LodFlatLevel = 3;
	/// A node gets meshes of its own only with at most this share of the triangles drawn in its place, else its children
	/// are drawn
	const double LodKeepShare = 0.5;
	/// Flat colour channels the same to this are one colour, so their materials simplify as one surface
	const double LodColourStep = 1.0 / 32.0;

	/// LodFlatMaterial in MATERIALS, added the first time
	std::uint32_t FlatMaterial()
	{
		auto &builder = *g_Builder;
		auto found = builder.materialInfo.find( LodFlatMaterial );
		if ( found != builder.materialInfo.end() )
			return found->second.index;
		gmxmap::Material material{};
		material.name = builder.strings.Add( LodFlatMaterial );
		material.surfaceProp = gmxmap::NoIndex;
		material.reflectivity[0] = material.reflectivity[1] = material.reflectivity[2] = 1.0f;
		MaterialInfo info;
		info.index = (std::uint32_t)builder.materials.size();
		builder.materials.push_back( material );
		builder.materialInfo.emplace( LodFlatMaterial, info );
		return info.index;
	}

	/// A material's average colour as a vertex's, 0xAARRGGBB, linear
	std::uint32_t AverageColour( std::uint32_t material )
	{
		const auto &reflectivity = g_Builder->materials[material].reflectivity;
		std::uint32_t colour = 0xFF000000u;
		for ( int k = 0; k < 3; ++k )
			colour |= (std::uint32_t)std::clamp( (int)std::lround( reflectivity[k] * 255.0f ), 0, 255 ) << ( 16 - 8 * k );
		return colour;
	}

	/// By material, the first material of its flat colour (LodColourStep)
	std::vector<std::uint32_t> g_lodColourOf;

	void FindLodColours()
	{
		const auto &materials = g_Builder->materials;
		std::map<std::array<long, 3>, std::uint32_t> first;
		g_lodColourOf.resize( materials.size() );
		for ( std::uint32_t m = 0; m < materials.size(); ++m )
		{
			std::array<long, 3> key;
			for ( int k = 0; k < 3; ++k )
				key[k] = std::lround( materials[m].reflectivity[k] / LodColourStep );
			g_lodColourOf[m] = first.emplace( key, m ).first->second;
		}
	}

	/// What a node holds, in the world, for the node above it
	struct LodContent
	{
		std::vector<gmxmap::Vertex> vertices;
		std::vector<DVector> positions;
		std::vector<std::uint32_t> indices;
		/// By triangle, in MATERIALS
		std::vector<std::uint32_t> materials;
		/// The most its surface is from the full detail one
		double error = 0.0;
	};

	struct LodBuild
	{
		gmxmap::LodNode node{};
		/// In the level below
		std::vector<std::uint32_t> children;
		LodContent content;
		std::map<std::uint32_t, MeshBuild> meshes;
		/// Triangles drawn in its place: its own, or its children's
		long long drawn = 0;
	};

	/// Whether a tile's mesh goes into the LOD: drawn opaque, not an overlay
	bool InLod( std::uint32_t key )
	{
		if ( key & OverlayMesh )
			return false;
		auto material = key & ~( DisplacementMesh | OverlayMesh | LayerMesh );
		return !( g_Builder->materials[material].flags & ( gmxmap::MaterialTranslucent | gmxmap::MaterialWater | gmxmap::MaterialNoDraw ) );
	}

	void AddTileContent( LodContent &content, const TileBuild &tile )
	{
		for ( const auto &entry : tile.meshes )
		{
			if ( !InLod( entry.first ) )
				continue;
			const auto &mesh = entry.second;
			auto material = entry.first & ~( DisplacementMesh | OverlayMesh | LayerMesh );
			auto base = (std::uint32_t)content.vertices.size();
			for ( const auto &vertex : mesh.vertices )
			{
				content.vertices.push_back( vertex );
				content.positions.push_back( tile.corner + DVector( vertex.position[0], vertex.position[1], vertex.position[2] ) );
			}
			for ( auto index : mesh.indices )
				content.indices.push_back( base + index );
			content.materials.insert( content.materials.end(), mesh.indices.size() / 3, material );
		}
	}

	/// By material, its texture's size in texels
	std::vector<std::array<double, 2>> g_lodTextureSize;

	/// A face's texels are from its own origin, a whole number of textures from its neighbours'. Faces of a material that
	/// meet where their textures run on are moved to one origin, so the simplifier sees one surface
	void ContinueTextures( std::vector<gmxc::LayerVertex> &vertices, const std::vector<gmxc::LayerTriangle> &triangles )
	{
		// faces: triangles sharing vertices
		std::vector<std::uint32_t> parent( vertices.size() );
		std::iota( parent.begin(), parent.end(), 0u );
		auto root = [&]( std::uint32_t v ) {
			while ( parent[v] != v )
				v = parent[v] = parent[parent[v]];
			return v;
		};
		std::vector<std::uint32_t> material( vertices.size(), gmxmap::NoIndex );
		for ( const auto &triangle : triangles )
		{
			for ( int k = 0; k < 3; ++k )
			{
				material[triangle.vertices[k]] = triangle.material;
				parent[root( triangle.vertices[k] )] = root( triangle.vertices[0] );
			}
		}
		std::map<std::uint32_t, std::vector<std::uint32_t>> faces;
		std::map<std::tuple<double, double, double, std::uint32_t>, std::vector<std::uint32_t>> at;
		for ( std::uint32_t v = 0; v < vertices.size(); ++v )
		{
			if ( material[v] == gmxmap::NoIndex )
				continue;
			faces[root( v )].push_back( v );
			at[{ vertices[v].position[0], vertices[v].position[1], vertices[v].position[2], material[v] }].push_back( v );
		}
		std::map<std::uint32_t, std::array<double, 2>> moved;
		std::vector<std::uint32_t> queue;
		for ( const auto &start : faces )
		{
			if ( moved.count( start.first ) )
				continue;
			moved[start.first] = { 0.0, 0.0 };
			queue.assign( 1, start.first );
			for ( std::size_t i = 0; i < queue.size(); ++i )
			{
				auto face = queue[i];
				auto by = moved[face];
				for ( auto v : faces[face] )
				{
					const auto &size = g_lodTextureSize[material[v]];
					for ( auto w : at[{ vertices[v].position[0], vertices[v].position[1], vertices[v].position[2], material[v] }] )
					{
						auto other = root( w );
						if ( moved.count( other ) )
							continue;
						std::array<double, 2> step;
						bool runsOn = true;
						for ( int k = 0; k < 2; ++k )
						{
							double d = vertices[v].texel[k] + by[k] - vertices[w].texel[k];
							step[k] = std::round( d / size[k] ) * size[k];
							runsOn = runsOn && std::abs( d - step[k] ) < 0.05;
						}
						if ( !runsOn )
							continue;
						moved[other] = step;
						queue.push_back( other );
					}
				}
			}
		}
		for ( std::uint32_t v = 0; v < vertices.size(); ++v )
		{
			if ( material[v] == gmxmap::NoIndex )
				continue;
			const auto &by = moved[root( v )];
			vertices[v].texel[0] += by[0];
			vertices[v].texel[1] += by[1];
		}
	}

	/// Parts' content together, simplified to within error of the full detail surface: what's left of error after theirs.
	/// Vertices on the lines of grid stay. Flat, textures don't count and materials of one flat colour are one
	LodContent SimplifiedContent( const std::vector<const LodContent *> &parts, double error, double grid, bool flat )
	{
		std::vector<gmxc::LayerVertex> vertices;
		std::vector<gmxc::LayerTriangle> triangles;
		std::vector<std::pair<const LodContent *, std::uint32_t>> from;
		double below = 0.0;
		for ( const auto *part : parts )
		{
			below = std::max( below, part->error );
			auto base = (std::uint32_t)vertices.size();
			for ( std::uint32_t v = 0; v < part->vertices.size(); ++v )
			{
				gmxc::LayerVertex vertex{};
				for ( int axis = 0; axis < 3; ++axis )
					vertex.position[axis] = part->positions[v][axis];
				if ( !flat )
				{
					vertex.texel[0] = part->vertices[v].uv[0];
					vertex.texel[1] = part->vertices[v].uv[1];
				}
				vertices.push_back( vertex );
				from.push_back( { part, v } );
			}
			for ( std::size_t t = 0; t < part->materials.size(); ++t )
			{
				gmxc::LayerTriangle triangle{};
				for ( int k = 0; k < 3; ++k )
					triangle.vertices[k] = base + part->indices[t * 3 + k];
				triangle.material = flat ? g_lodColourOf[part->materials[t]] : part->materials[t];
				triangles.push_back( triangle );
			}
		}
		if ( !flat )
			ContinueTextures( vertices, triangles );
		LodContent out;
		std::vector<gmxc::LayerTriangle> kept;
		out.error = below + gmxc::SimplifyMesh( vertices, triangles, std::max( error - below, 0.0 ), grid, kept );
		std::vector<std::uint32_t> placed( vertices.size(), gmxmap::NoIndex );
		for ( const auto &triangle : kept )
		{
			for ( auto v : triangle.vertices )
			{
				if ( placed[v] == gmxmap::NoIndex )
				{
					placed[v] = (std::uint32_t)out.vertices.size();
					out.vertices.push_back( from[v].first->vertices[from[v].second] );
					out.vertices.back().uv[0] = (float)vertices[v].texel[0];
					out.vertices.back().uv[1] = (float)vertices[v].texel[1];
					out.positions.push_back( from[v].first->positions[from[v].second] );
				}
				out.indices.push_back( placed[v] );
			}
			out.materials.push_back( triangle.material );
		}
		return out;
	}

	/// A node's content as meshes from its corner, one a material. Triangles touching and facing near one way make a face,
	/// with its own lightmap of luxels luxelSize apart
	std::map<std::uint32_t, MeshBuild> LodMeshes( const LodContent &content, const DVector &corner, double luxelSize, std::uint32_t flat )
	{
		std::map<std::uint32_t, MeshBuild> meshes;
		std::size_t count = content.materials.size();
		std::vector<DVector> normals( count );
		std::map<std::array<double, 3>, std::vector<std::uint32_t>> touching;
		for ( std::size_t t = 0; t < count; ++t )
		{
			const DVector &a = content.positions[content.indices[t * 3]];
			const DVector &b = content.positions[content.indices[t * 3 + 1]];
			const DVector &c = content.positions[content.indices[t * 3 + 2]];
			// clockwise seen from the front
			DVector normal = CrossProduct( c - a, b - a );
			double length = VectorLength( normal );
			normals[t] = length > 1e-9 ? normal * ( 1.0 / length ) : DVector( 0, 0, 0 );
			for ( int k = 0; k < 3; ++k )
			{
				const DVector &p = content.positions[content.indices[t * 3 + k]];
				touching[{ p.x, p.y, p.z }].push_back( (std::uint32_t)t );
			}
		}
		std::vector<bool> taken( count );
		std::vector<std::uint32_t> face;
		for ( std::size_t seed = 0; seed < count; ++seed )
		{
			if ( taken[seed] )
				continue;
			// the seed's neighbours facing near its way, and theirs
			face.assign( 1, (std::uint32_t)seed );
			taken[seed] = true;
			const DVector front = normals[seed];
			bool facing = VectorLength( front ) > 0.5;
			for ( std::size_t i = 0; i < face.size() && facing; ++i )
			{
				auto t = face[i];
				for ( int k = 0; k < 3; ++k )
				{
					const DVector &p = content.positions[content.indices[t * 3 + k]];
					for ( auto other : touching[{ p.x, p.y, p.z }] )
					{
						if ( taken[other] || content.materials[other] != content.materials[seed] || DotProduct( normals[other], front ) < LodFaceNormalDot )
							continue;
						taken[other] = true;
						face.push_back( other );
					}
				}
			}

			std::map<std::uint32_t, std::uint32_t> local;
			std::vector<std::uint32_t> order;
			std::vector<DVector> points;
			for ( auto t : face )
			{
				for ( int k = 0; k < 3; ++k )
				{
					auto v = content.indices[t * 3 + k];
					if ( local.emplace( v, (std::uint32_t)order.size() ).second )
					{
						order.push_back( v );
						points.push_back( content.positions[v] );
					}
				}
			}
			auto &mesh = meshes[flat != gmxmap::NoIndex ? flat : content.materials[seed]];
			FaceTexture texture;
			TightLuxelAxes( facing ? front : DVector( 0, 0, 1 ), points, texture.luxelU, texture.luxelV );
			texture.luxelSize = luxelSize;
			auto luxels = PlaceLuxels( mesh, texture, points.data(), (int)points.size() );
			auto base = (std::uint32_t)mesh.vertices.size();
			for ( std::size_t i = 0; i < order.size(); ++i )
			{
				gmxmap::Vertex vertex = content.vertices[order[i]];
				if ( flat != gmxmap::NoIndex )
					vertex.colour = AverageColour( content.materials[seed] );
				for ( int axis = 0; axis < 3; ++axis )
					vertex.position[axis] = (float)( points[i][axis] - corner[axis] );
				luxels.Set( vertex, points[i] );
				mesh.vertices.push_back( vertex );
			}
			for ( auto t : face )
			{
				for ( int k = 0; k < 3; ++k )
					mesh.indices.push_back( base + local[content.indices[t * 3 + k]] );
			}
		}
		return meshes;
	}

	/// Index halved toward minus infinity: the node of the level above it's in
	int LodParentIndex( int index )
	{
		return index >= 0 ? index / 2 : -( ( -index + 1 ) / 2 );
	}

	/// The LOD tree over tiles, each tile's leaf set. Its nodes' meshes go in lodMeshes, their vertices and indices after
	/// the tiles'. The root is first and a node's children are together
	void WriteLod( std::vector<gmxmap::Tile> &tiles, std::vector<gmxmap::LodNode> &nodes, std::vector<gmxmap::Mesh> &lodMeshes,
		std::vector<gmxmap::Vertex> &vertices, std::vector<std::uint32_t> &indices )
	{
		auto &builder = *g_Builder;
		double tileSize = builder.tileSize;
		std::uint32_t flatMaterial = FlatMaterial();
		FindLodColours();
		g_lodTextureSize.assign( builder.materials.size(), { 1.0, 1.0 } );
		for ( const auto &entry : builder.materialInfo )
		{
			if ( entry.second.index < g_lodTextureSize.size() )
				g_lodTextureSize[entry.second.index] = { (double)std::max( entry.second.width, 1 ), (double)std::max( entry.second.height, 1 ) };
		}
		std::vector<const TileBuild *> tileBuilds;
		std::vector<std::vector<LodBuild>> levels( 1 );
		for ( const auto &entry : builder.tiles )
		{
			LodBuild leaf;
			leaf.node.index[0] = entry.first.x;
			leaf.node.index[1] = entry.first.y;
			leaf.node.index[2] = entry.first.z;
			leaf.node.firstChild = gmxmap::NoIndex;
			leaf.node.atlas = gmxmap::NoIndex;
			for ( const auto &mesh : entry.second.meshes )
			{
				if ( InLod( mesh.first ) )
					leaf.drawn += (long long)mesh.second.indices.size() / 3;
			}
			levels[0].push_back( std::move( leaf ) );
			tileBuilds.push_back( &entry.second );
		}
		int triangles = 0;
		while ( levels.back().size() > 1 )
		{
			int level = (int)levels.size();
			auto &below = levels.back();
			std::map<std::array<int, 3>, std::uint32_t> placed;
			std::vector<LodBuild> above;
			for ( std::uint32_t i = 0; i < below.size(); ++i )
			{
				std::array<int, 3> key;
				for ( int axis = 0; axis < 3; ++axis )
					key[axis] = LodParentIndex( below[i].node.index[axis] );
				auto found = placed.emplace( key, (std::uint32_t)above.size() );
				if ( found.second )
				{
					LodBuild node;
					node.node.level = (std::uint32_t)level;
					for ( int axis = 0; axis < 3; ++axis )
						node.node.index[axis] = key[axis];
					node.node.atlas = gmxmap::NoIndex;
					above.push_back( std::move( node ) );
				}
				above[found.first->second].children.push_back( i );
			}
			// nodes either side of 0 on an axis never share a parent: one root over what's left, its corner the origin
			bool root = above.size() == below.size();
			if ( root )
			{
				above.assign( 1, LodBuild() );
				above[0].node.level = (std::uint32_t)level;
				above[0].node.atlas = gmxmap::NoIndex;
				above[0].children.resize( below.size() );
				std::iota( above[0].children.begin(), above[0].children.end(), 0u );
			}

			double width = ldexp( tileSize, level );
			double luxelSize = width / LodLuxelsAcross;
			std::atomic<long long> in{ 0 };
			std::vector<std::uint32_t> order( above.size() );
			std::iota( order.begin(), order.end(), 0u );
			std::for_each( std::execution::par, order.begin(), order.end(), [&]( std::uint32_t n ) {
				auto &node = above[n];
				std::vector<const LodContent *> parts;
				LodContent tilesContent;
				if ( level == 1 )
				{
					for ( auto child : node.children )
						AddTileContent( tilesContent, *tileBuilds[child] );
					parts.push_back( &tilesContent );
				}
				else
				{
					for ( auto child : node.children )
						parts.push_back( &below[child].content );
				}
				for ( const auto *part : parts )
					in += (long long)part->materials.size();
				long long instead = 0;
				for ( auto child : node.children )
					instead += below[child].drawn;
				node.content = SimplifiedContent( parts, width * LodErrorShare, root ? 0.0 : width, level >= LodFlatLevel );
				node.node.error = (float)node.content.error;
				node.node.switchDistance = (float)std::max( node.content.error * LodPixelDistance, luxelSize * LodPixelDistance / LodLuxelPixels );
				node.drawn = (long long)node.content.materials.size();
				if ( node.drawn > instead * LodKeepShare )
				{
					node.drawn = instead;
					return;
				}
				DVector corner( node.node.index[0] * width, node.node.index[1] * width, node.node.index[2] * width );
				node.meshes = LodMeshes( node.content, corner, luxelSize, level >= LodFlatLevel ? flatMaterial : gmxmap::NoIndex );
			} );
			for ( auto &node : below )
				node.content = LodContent();
			long long out = 0, kept = 0;
			int keptNodes = 0;
			double worst = 0.0;
			for ( const auto &node : above )
			{
				out += (long long)node.content.materials.size();
				worst = std::max( worst, node.content.error );
				if ( !node.meshes.empty() )
				{
					kept += (long long)node.content.materials.size();
					++keptNodes;
				}
			}
			triangles += (int)kept;
			Msg( "LOD level %d: %lld triangles from %lld, error at most %.2f of %.2f, %d of %d nodes kept with %lld\n", level, out, in.load(), worst,
				width * LodErrorShare, keptNodes, (int)above.size(), kept );
			levels.push_back( std::move( above ) );
		}

		// root first, then each node's children together
		std::vector<std::pair<int, std::uint32_t>> order;
		std::map<std::pair<int, std::uint32_t>, std::uint32_t> at;
		for ( std::uint32_t i = 0; i < levels.back().size(); ++i )
			order.push_back( { (int)levels.size() - 1, i } );
		for ( std::size_t k = 0; k < order.size(); ++k )
		{
			auto [level, i] = order[k];
			auto &build = levels[level][i];
			at[order[k]] = (std::uint32_t)k;
			if ( level > 0 )
			{
				build.node.firstChild = (std::uint32_t)order.size();
				build.node.childCount = (std::uint32_t)build.children.size();
				for ( auto child : build.children )
					order.push_back( { level - 1, child } );
			}
			build.node.meshFirst = (std::uint32_t)lodMeshes.size();
			for ( const auto &entry : build.meshes )
				WriteMesh( entry.first, entry.second, lodMeshes, vertices, indices, entry.first == flatMaterial ? gmxmap::MeshColourInLight : 0 );
			build.node.meshCount = (std::uint32_t)lodMeshes.size() - build.node.meshFirst;
			build.meshes.clear();
			nodes.push_back( build.node );
		}
		for ( std::uint32_t t = 0; t < tiles.size(); ++t )
			tiles[t].lodNode = at[{ 0, t }];
		Msg( "gmxc: LOD of %d levels, %d nodes, %d meshes, %d triangles\n", (int)levels.size(), (int)nodes.size(), (int)lodMeshes.size(), triangles );
	}
}

void GmxcWrite()
{
	auto &builder = *g_Builder;
	std::array<gmxmap::Lump, gmxmap::LumpCount> lumps{};

	gmxmap::World world{};
	world.tileSize = builder.tileSize;
	world.lighting = builder.lighting;
	world.worldGeneration = builder.worldGeneration;
	world.groundLuxelSize = (float)builder.groundLuxelSize;
	world.lightCompression = builder.lightCompression;
	std::vector<gmxmap::Column> columns;
	gmxmap::Bytes columnData;
	WriteGround( world, columns, columnData );

	std::vector<gmxmap::Tile> tiles;
	std::vector<gmxmap::Mesh> meshes;
	std::vector<gmxmap::Vertex> vertices;
	std::vector<std::uint32_t> indices;
	std::vector<gmxmap::Instance> instances;
	std::vector<gmxmap::Piece> pieces;
	for ( int i = 0; i < 3; ++i )
	{
		world.tileMin[i] = INT_MAX;
		world.tileMax[i] = INT_MIN;
	}
	for ( auto &entry : builder.tiles )
	{
		const auto &key = entry.first;
		auto &tile = entry.second;
		gmxmap::Tile out{};
		out.index[0] = key.x;
		out.index[1] = key.y;
		out.index[2] = key.z;
		out.flags = tile.solid ? gmxmap::TileSolid : 0;
		out.lodNode = gmxmap::NoIndex;
		out.meshFirst = (std::uint32_t)meshes.size();
		for ( auto &meshEntry : tile.meshes )
			WriteMesh( meshEntry.first, meshEntry.second, meshes, vertices, indices );
		out.meshCount = (std::uint32_t)meshes.size() - out.meshFirst;
		out.instanceFirst = (std::uint32_t)instances.size();
		instances.insert( instances.end(), tile.instances.begin(), tile.instances.end() );
		out.instanceCount = (std::uint32_t)tile.instances.size();
		out.pieceFirst = (std::uint32_t)pieces.size();
		for ( auto hull : tile.hulls )
			pieces.push_back( { hull, gmxmap::NoIndex } );
		out.pieceCount = (std::uint32_t)tile.hulls.size();
		SetBounds( out.boundsMin, out.boundsMax, tile );
		tiles.push_back( out );
		int index[3] = { key.x, key.y, key.z };
		for ( int i = 0; i < 3; ++i )
		{
			world.tileMin[i] = std::min( world.tileMin[i], index[i] );
			world.tileMax[i] = std::max( world.tileMax[i], index[i] );
		}
	}
	if ( tiles.empty() )
	{
		for ( int i = 0; i < 3; ++i )
			world.tileMin[i] = world.tileMax[i] = 0;
	}
	std::vector<gmxmap::LodNode> lodNodes;
	std::vector<gmxmap::Mesh> lodMeshes;
	WriteLod( tiles, lodNodes, lodMeshes, vertices, indices );
	world.tileCount = (std::uint32_t)tiles.size();
	world.columnCount = (std::uint32_t)columns.size();

	std::vector<gmxmap::Sea> seas;
	if ( builder.sea.on )
	{
		gmxmap::Sea sea{};
		sea.surface = builder.sea.surface;
		sea.bottom = builder.sea.surface - builder.sea.depth;
		// the whole map, and more
		sea.areaMin[0] = sea.areaMin[1] = -GMX_MAX_COORD;
		sea.areaMax[0] = sea.areaMax[1] = GMX_MAX_COORD;
		sea.surfaceMaterial = MaterialOf( builder.sea.material ).index;
		sea.undersideMaterial = builder.sea.underside.empty() ? gmxmap::NoIndex : MaterialOf( builder.sea.underside ).index;
		sea.contents = CONTENTS_WATER;
		seas.push_back( sea );
	}
	world.seaCount = (std::uint32_t)seas.size();

	gmxmap::Bytes columnLump = gmxmap::BytesOf( columns );
	for ( auto &column : columns )
		column.dataOffset += columnLump.size();
	columnLump = gmxmap::BytesOf( columns );
	columnLump.insert( columnLump.end(), columnData.begin(), columnData.end() );

	lumps[gmxmap::WorldLump].data = gmxmap::BytesOf( std::vector<gmxmap::World>{ world } );
	lumps[gmxmap::TilesLump].data = gmxmap::BytesOf( tiles );
	lumps[gmxmap::ColumnsLump].data = columnLump;
	lumps[gmxmap::VerticesLump].data = gmxmap::BytesOf( vertices );
	lumps[gmxmap::IndicesLump].data = gmxmap::BytesOf( indices );
	lumps[gmxmap::MeshesLump].data = gmxmap::BytesOf( meshes );
	lumps[gmxmap::LodNodesLump].data = gmxmap::BytesOf( lodNodes );
	lumps[gmxmap::LodMeshesLump].data = gmxmap::BytesOf( lodMeshes );
	lumps[gmxmap::ModelsLump].data = gmxmap::BytesOf( builder.models );
	lumps[gmxmap::HullsLump].data = gmxmap::BytesOf( builder.hulls );
	lumps[gmxmap::HullDataLump].data = gmxmap::WriteHullData( builder.hullData );
	lumps[gmxmap::PiecesLump].data = gmxmap::BytesOf( pieces );
	lumps[gmxmap::InstancesLump].data = gmxmap::BytesOf( instances );
	lumps[gmxmap::SeasLump].data = gmxmap::BytesOf( seas );
	lumps[gmxmap::MaterialsLump].data = gmxmap::BytesOf( builder.materials );
	// last: MaterialOf adds strings
	lumps[gmxmap::StringsLump].data = builder.strings.Write();
	// Zstandard where it's smaller
	for ( auto &lump : lumps )
		lump.compress = true;

	char fileName[1024];
	V_strncpy( fileName, source, sizeof( fileName ) );
	V_DefaultExtension( fileName, ".bsp", sizeof( fileName ) );
	std::vector<std::uint8_t> stub;
	if ( !ReadWholeFile( fileName, stub ) )
		Error( "gmxc: can't read back %s\n", fileName );
	UnlightStubFaces( stub );
	gmxmap::Bytes out;
	std::string error;
	if ( !gmxmap::Attach( stub, lumps, out, &error ) )
		Error( "gmxc: %s: %s\n", fileName, error.c_str() );
	FILE *file = fopen( fileName, "wb" );
	if ( !file || fwrite( out.data(), 1, out.size(), file ) != out.size() )
		Error( "gmxc: can't write %s\n", fileName );
	fclose( file );
	Msg( "gmxc: wrote %s, %d tiles, %d meshes, %d vertices, %d instances, %d columns, %.1f MB\n", fileName, (int)tiles.size(),
		(int)meshes.size(), (int)vertices.size(), (int)instances.size(), (int)columns.size(), out.size() / 1048576.0 );
	delete g_Builder;
	g_Builder = nullptr;
}
