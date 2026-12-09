#include "vrad.h"
#include "gmx_light.h"
#include "trace_world.h"
#include "frames.h"
#include "gmxmaplib.h"
#include "mathlib/anorms.h"
#include "mathlib/bumpvects.h"
#include "mathlib/halton.h"
#include "coordsize.h"
#include "studio.h"
#include "optimize.h"
#include "pacifier.h"
#include "tier1/utlbuffer.h"

#ifdef GMX_VRAD_GPU
#include "gpu/gmx_gpu.h"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

bool LoadStudioModel( char const *pModelName, CUtlBuffer &buf );
bool LoadVTXFile( char const *pModelName, const studiohdr_t *pStudioHdr, CUtlBuffer &buf );

bool g_bGmxNoGpu = false;

namespace
{
	// A ground or mesh triangle's ray id is its index in World::triangles, its low 24 bits as they are and the rest from
	// bit 27 up, past TRACE_ID_SKY, TRACE_ID_OPAQUE and TRACE_ID_STATICPROP. An instance's is TRACE_ID_STATICPROP and the
	// instance's index
	const std::uint32_t TriangleIdLow = 0x00FFFFFF;
	const int TriangleIdHighShift = 27;
	// up to the sign bit
	const std::size_t MaxTriangles = std::size_t( 1 ) << ( 24 + 31 - TriangleIdHighShift );

	int32 RayIdOf( std::uint32_t triangle )
	{
		return (int32)( ( triangle & TriangleIdLow ) | ( ( triangle >> 24 ) << TriangleIdHighShift ) );
	}

	std::uint32_t TriangleOfRayId( int32 id )
	{
		return ( (std::uint32_t)id & TriangleIdLow ) | ( ( (std::uint32_t)id >> TriangleIdHighShift ) << 24 );
	}
	const std::uint32_t None = 0xFFFFFFFFu;

	// how far a sample sits off its surface
	const double SampleNudge = 1.0;
	// rays a luxel gathers bounced light with
	const int BounceRays = 64;
	const unsigned MaxBounces = 8;
	// bouncing stops once a bounce changes the bounced light by less than this share of it
	const double BounceSettled = 0.005;
	// ambient samples through a tile's content. Those over the ground are gmxmap::GroundAmbientStep apart
	const double TileAmbientSpacing = 256.0;
	// surfaces are placed, lit and written in batches of about this many samples, and ambient samples are lit this many at a time
	const std::size_t BatchSamples = 1 << 22;

	struct Triangle
	{
		// in World::surfaces, None for a surface without light
		std::uint32_t surface;
		// a mesh triangle's vertices in World::vertices, None for the ground's
		std::uint32_t vertex[3];
	};

	// A column's lightmap or a mesh's chart, and a sample for each of its luxels that a triangle covers
	struct Surface
	{
		bool column = false;
		// in COLUMNS or MESHES
		std::uint32_t index = 0;
		int width = 0;
		int height = 0;
		bool bumped = false;
		Vector reflectivity;
		// the corner its mesh's positions are from
		DVector corner;
		// by luxel, its sample or -1, and by sample, its luxel. Both empty when every luxel has the sample of its index
		std::vector<std::int32_t> slots;
		std::vector<std::int32_t> luxels;
		int samples = 0;
		// samples with no position or normal, which take no bounced light on the GPU
		std::vector<int> stray;
		// by sample, only while it's placed (Place)
		std::vector<DVector> positions;
		std::vector<Vector> normals;
		// three a sample when bumped
		std::vector<Vector> bumpNormals;
		// a MeshColourInLight mesh's: its vertices' colours there, which its lightmap takes on
		bool colourInLight = false;
		std::vector<Vector> colours;
		// a column's luxels under a mesh lying on the ground (MarkBuried)
		std::vector<char> buried;
		// by style: per map, a light per sample. Only while it's lit for writing
		std::map<int, std::vector<Vector>> direct;
		// by sample: style 0's direct light on the flat map, what bounces carry
		std::vector<Vector> lit;
		// flat, the latest bounce, empty before the first
		std::vector<Vector> bounced;
		std::vector<Vector> gathered;

		int Luxels() const { return width * height; }
		int Maps() const { return bumped ? NUM_BUMP_VECTS + 1 : 1; }
		int SlotOf( int luxel ) const { return slots.empty() ? luxel : slots[luxel]; }
		int LuxelOf( int sample ) const { return luxels.empty() ? sample : luxels[sample]; }
	};

	struct InstanceModel
	{
		bool loaded = false;
		CUtlBuffer mdl;
		CUtlBuffer vtx;
		studiohdr_t *hdr = nullptr;
	};

	struct World
	{
		std::string path;
		gmxmap::Bytes file;
		gmxmap::Map map;
		gmxmap::World world{};
		std::vector<std::string> strings;
		std::vector<gmxmap::Tile> tiles;
		std::vector<gmxmap::Column> columns;
		std::vector<gmxmap::ColumnSamples> samples;
		std::vector<gmxmap::Vertex> vertices;
		std::vector<std::uint32_t> indices;
		std::vector<gmxmap::Mesh> meshes;
		std::vector<gmxmap::Model> models;
		std::vector<gmxmap::Instance> instances;
		std::vector<gmxmap::Material> materials;
		// MESHES then LOD_MESHES, the first tileMeshes MESHES'
		std::uint32_t tileMeshes = 0;
		// by mesh, the corner its positions are from: its tile's or its LOD node's
		std::vector<DVector> meshCorner;
		// by mesh, how far its samples sit out from its surface: a LOD mesh's error, as it can be that far inside what it stands for
		std::vector<float> meshLift;
		std::map<std::pair<int, int>, std::uint32_t> columnAt;
		double groundLuxelSize = gmxmap::DefaultGroundLuxelSize;

		std::vector<Surface> surfaces;
		std::vector<std::uint32_t> columnSurface;
		std::vector<std::uint32_t> meshSurface;
		std::vector<Triangle> triangles;
		std::map<std::string, std::unique_ptr<InstanceModel>> instanceModels;
		// by instance: its model, or null
		std::vector<InstanceModel *> instanceModel;
		std::vector<std::vector<Vector>> instanceLight;
		gmxmap::Ambient ambient;
		Vector skyAmbient;
		int bounces = 0;
		int bounceRays = BounceRays;
		// cosine weighted directions about +z, the same for every point
		std::vector<Vector> hemisphere;
#ifdef GMX_VRAD_GPU
		// everything the ray tracer has, for the GPU, each with its triangle in triangles or None for an instance's
		std::vector<gmxgpu::Triangle> traced;
#endif
	};

	World *g_pWorld = nullptr;

	// Lets go of a container's memory. v = {} only empties a vector
	template <class T>
	void Drop( T &v )
	{
		T().swap( v );
	}

	void NeedCpuTracer();

	// Keeps a triangle the ray tracer has for the GPU, with its triangle in triangles or None
	void TraceOnGpu( const DVector &a, const DVector &b, const DVector &c, std::uint32_t id )
	{
#ifdef GMX_VRAD_GPU
		gmxgpu::Triangle triangle;
		for ( int k = 0; k < 3; k++ )
		{
			triangle.a[k] = a[k];
			triangle.b[k] = b[k];
			triangle.c[k] = c[k];
		}
		triangle.id = id;
		g_pWorld->traced.push_back( triangle );
#endif
	}

	template <class T>
	std::vector<T> Records( int lump )
	{
		return gmxmap::RecordsOf<T>( g_pWorld->map.lumps[lump].data );
	}

	DVector TileCorner( const gmxmap::Tile &tile )
	{
		double size = g_pWorld->world.tileSize;
		return DVector( tile.index[0] * size, tile.index[1] * size, tile.index[2] * size );
	}

	Vector Unpacked( std::uint32_t normal )
	{
		float x, y, z;
		gmxmap::UnpackNormal( normal, x, y, z );
		Vector n( x, y, z );
		VectorNormalize( n );
		return n;
	}

	// ---- the heightfield

	double SampleHeight( std::uint32_t column, std::uint32_t i, std::uint32_t j )
	{
		const auto &world = g_pWorld->world;
		return g_pWorld->samples[column].heights[(std::size_t)j * world.samplesPerColumn + i] * world.heightScale + world.heightOffset;
	}

	bool IsHole( std::uint32_t column, std::uint32_t i, std::uint32_t j )
	{
		std::size_t bit = (std::size_t)j * g_pWorld->world.samplesPerColumn + i;
		return ( g_pWorld->samples[column].holes[bit / 8] >> ( bit % 8 ) ) & 1;
	}

	// In the column's cells, cut south-west to north-east: an east triangle (0,0)(1,0)(1,1), a north one (0,0)(1,1)(0,1)
	double HeightIn( std::uint32_t column, double x, double y )
	{
		const auto &world = g_pWorld->world;
		const auto &record = g_pWorld->columns[column];
		int cells = (int)world.samplesPerColumn - 1;
		double u = ( x - record.index[0] * world.tileSize ) / world.heightSpacing;
		double v = ( y - record.index[1] * world.tileSize ) / world.heightSpacing;
		int i = std::clamp( (int)floor( u ), 0, cells - 1 );
		int j = std::clamp( (int)floor( v ), 0, cells - 1 );
		double fx = std::clamp( u - i, 0.0, 1.0 ), fy = std::clamp( v - j, 0.0, 1.0 );
		double h00 = SampleHeight( column, i, j ), h10 = SampleHeight( column, i + 1, j );
		double h01 = SampleHeight( column, i, j + 1 ), h11 = SampleHeight( column, i + 1, j + 1 );
		if ( fx >= fy )
			return h00 + fx * ( h10 - h00 ) + fy * ( h11 - h10 );
		return h00 + fy * ( h01 - h00 ) + fx * ( h11 - h01 );
	}

	// The ground's height at a point, from the column it's in
	bool GroundHeight( double x, double y, double &height )
	{
		double size = g_pWorld->world.tileSize;
		auto found = g_pWorld->columnAt.find( { (int)floor( x / size ), (int)floor( y / size ) } );
		if ( found == g_pWorld->columnAt.end() )
			return false;
		height = HeightIn( found->second, x, y );
		return true;
	}

	Vector GroundNormal( std::uint32_t column, double x, double y )
	{
		double d = g_pWorld->world.heightSpacing;
		double h = HeightIn( column, x, y );
		double east = h, west = h, north = h, south = h;
		if ( !GroundHeight( x + d, y, east ) )
			east = h;
		if ( !GroundHeight( x - d, y, west ) )
			west = h;
		if ( !GroundHeight( x, y + d, north ) )
			north = h;
		if ( !GroundHeight( x, y - d, south ) )
			south = h;
		Vector n( (float)( ( west - east ) / ( 2.0 * d ) ), (float)( ( south - north ) / ( 2.0 * d ) ), 1.0f );
		VectorNormalize( n );
		return n;
	}

	// ---- surfaces

	bool Bumped( std::uint32_t material )
	{
		return material < g_pWorld->materials.size() && ( g_pWorld->materials[material].flags & gmxmap::MaterialBumped );
	}

	Vector ReflectivityOf( std::uint32_t material )
	{
		if ( material >= g_pWorld->materials.size() )
			return Vector( 0.5f, 0.5f, 0.5f );
		const auto &r = g_pWorld->materials[material].reflectivity;
		return Vector( r[0], r[1], r[2] );
	}

	// Whether a mesh blocks light: drawn opaque and not an overlay
	bool BlocksLight( const gmxmap::Mesh &mesh )
	{
		if ( mesh.flags & ( gmxmap::MeshTranslucent | gmxmap::MeshNoShadow ) )
			return false;
		if ( mesh.material >= g_pWorld->materials.size() )
			return true;
		return !( g_pWorld->materials[mesh.material].flags & ( gmxmap::MaterialTranslucent | gmxmap::MaterialWater | gmxmap::MaterialNoDraw ) );
	}

	void SetBumpNormals( Surface &surface, int sample, const Vector &s, const Vector &t )
	{
		Vector bumps[NUM_BUMP_VECTS];
		GetBumpNormals( s, t, surface.normals[sample], surface.normals[sample], bumps );
		for ( int k = 0; k < NUM_BUMP_VECTS; k++ )
			surface.bumpNormals[(std::size_t)sample * NUM_BUMP_VECTS + k] = bumps[k];
	}

	void Allocate( Surface &surface, int samples )
	{
		surface.samples = samples;
		surface.positions.assign( samples, DVector( 0, 0, 0 ) );
		surface.normals.assign( samples, Vector( 0, 0, 1 ) );
		if ( surface.bumped )
			surface.bumpNormals.assign( (std::size_t)samples * NUM_BUMP_VECTS, Vector( 0, 0, 1 ) );
		if ( surface.colourInLight )
			surface.colours.assign( samples, Vector( 1, 1, 1 ) );
	}

	// 0xAARRGGBB, 0 to 1
	Vector ColourOf( std::uint32_t colour )
	{
		return Vector( ( ( colour >> 16 ) & 255 ) / 255.0f, ( ( colour >> 8 ) & 255 ) / 255.0f, ( colour & 255 ) / 255.0f );
	}

	Surface ColumnSurface( std::uint32_t c )
	{
		const auto &world = g_pWorld->world;
		const auto &record = g_pWorld->columns[c];
		Surface surface;
		surface.column = true;
		surface.index = c;
		surface.width = surface.height = (int)( world.tileSize / g_pWorld->groundLuxelSize ) + 1;
		surface.bumped = Bumped( record.material );
		surface.reflectivity = ReflectivityOf( record.material );
		surface.corner = DVector( record.index[0] * world.tileSize, record.index[1] * world.tileSize, 0.0 );
		surface.samples = surface.Luxels();
		return surface;
	}

	void PlaceColumn( Surface &surface )
	{
		std::uint32_t c = surface.index;
		Allocate( surface, surface.Luxels() );
		for ( int j = 0; j < surface.height; j++ )
		{
			for ( int i = 0; i < surface.width; i++ )
			{
				int luxel = j * surface.width + i;
				double x = surface.corner.x + i * g_pWorld->groundLuxelSize;
				double y = surface.corner.y + j * g_pWorld->groundLuxelSize;
				surface.positions[luxel] = DVector( x, y, HeightIn( c, x, y ) );
				surface.normals[luxel] = GroundNormal( c, x, y );
				// the ground's texture runs along +x and -y
				if ( surface.bumped )
					SetBumpNormals( surface, luxel, Vector( 1, 0, 0 ), Vector( 0, -1, 0 ) );
			}
		}
	}

	// The texture's u and v directions over a triangle, as world vectors per texel
	void TextureAxes( const DVector p[3], const float uv[3][2], Vector &s, Vector &t )
	{
		DVector e1 = p[1] - p[0], e2 = p[2] - p[0];
		double du1 = uv[1][0] - uv[0][0], dv1 = uv[1][1] - uv[0][1];
		double du2 = uv[2][0] - uv[0][0], dv2 = uv[2][1] - uv[0][1];
		double det = du1 * dv2 - du2 * dv1;
		if ( fabs( det ) < 1e-12 )
		{
			s.Init( 1, 0, 0 );
			t.Init( 0, 1, 0 );
			return;
		}
		s = ToVector( ( e1 * dv2 - e2 * dv1 ) / det );
		t = ToVector( ( e2 * du1 - e1 * du2 ) / det );
		VectorNormalize( s );
		VectorNormalize( t );
	}

	// Each luxel whose centre a triangle covers takes its point there; luxels around the triangle up to a luxel away
	// that nothing covers take the triangle's nearest point. Into a surface with a sample for every luxel, and covered
	// marking the ones that got one
	void PlaceMeshSamples( Surface &surface, const gmxmap::Mesh &mesh, std::vector<char> &covered )
	{
		std::vector<float> distance( surface.Luxels(), 1e30f );
		covered.assign( surface.Luxels(), 0 );
		for ( std::uint32_t k = 0; k + 2 < mesh.indexCount; k += 3 )
		{
			const gmxmap::Vertex *v[3];
			DVector p[3];
			float uv[3][2];
			for ( int n = 0; n < 3; n++ )
			{
				v[n] = &g_pWorld->vertices[mesh.vertexFirst + g_pWorld->indices[mesh.indexFirst + k + n]];
				p[n] = surface.corner + DVector( v[n]->position[0], v[n]->position[1], v[n]->position[2] );
				uv[n][0] = v[n]->uv[0];
				uv[n][1] = v[n]->uv[1];
			}
			Vector s, t;
			TextureAxes( p, uv, s, t );
			Vector2D a( v[0]->luxel[0], v[0]->luxel[1] ), b( v[1]->luxel[0], v[1]->luxel[1] ), c( v[2]->luxel[0], v[2]->luxel[1] );
			float area = ( b.x - a.x ) * ( c.y - a.y ) - ( c.x - a.x ) * ( b.y - a.y );
			if ( fabs( area ) < 1e-6f )
				continue;
			int x0 = (std::max)( (int)floor( (std::min)( { a.x, b.x, c.x } ) ) - 1, 0 );
			int y0 = (std::max)( (int)floor( (std::min)( { a.y, b.y, c.y } ) ) - 1, 0 );
			int x1 = (std::min)( (int)ceil( (std::max)( { a.x, b.x, c.x } ) ) + 1, surface.width - 1 );
			int y1 = (std::min)( (int)ceil( (std::max)( { a.y, b.y, c.y } ) ) + 1, surface.height - 1 );
			for ( int y = y0; y <= y1; y++ )
			{
				for ( int x = x0; x <= x1; x++ )
				{
					Vector2D q( x + 0.5f, y + 0.5f );
					float w1 = ( ( q.x - a.x ) * ( c.y - a.y ) - ( c.x - a.x ) * ( q.y - a.y ) ) / area;
					float w2 = ( ( b.x - a.x ) * ( q.y - a.y ) - ( q.x - a.x ) * ( b.y - a.y ) ) / area;
					float w0 = 1.0f - w1 - w2;
					// outside: the nearest point, by clamping the weights
					float c0 = (std::max)( w0, 0.0f ), c1 = (std::max)( w1, 0.0f ), c2 = (std::max)( w2, 0.0f );
					float sum = c0 + c1 + c2;
					c0 /= sum;
					c1 /= sum;
					c2 /= sum;
					Vector2D nearest( a.x * c0 + b.x * c1 + c.x * c2, a.y * c0 + b.y * c1 + c.y * c2 );
					float away = ( nearest - q ).Length();
					if ( w0 >= 0.0f && w1 >= 0.0f && w2 >= 0.0f )
						away = 0.0f;
					int luxel = y * surface.width + x;
					if ( away > 1.0f || away >= distance[luxel] )
						continue;
					distance[luxel] = away;
					surface.positions[luxel] = p[0] * c0 + p[1] * c1 + p[2] * c2;
					Vector normal = Unpacked( v[0]->normal ) * c0 + Unpacked( v[1]->normal ) * c1 + Unpacked( v[2]->normal ) * c2;
					VectorNormalize( normal );
					surface.normals[luxel] = normal;
					if ( surface.colourInLight )
						surface.colours[luxel] = ColourOf( v[0]->colour ) * c0 + ColourOf( v[1]->colour ) * c1 + ColourOf( v[2]->colour ) * c2;
					covered[luxel] = 1;
					if ( surface.bumped )
						SetBumpNormals( surface, luxel, s, t );
				}
			}
		}
	}

	// Its samples are found the first time it's placed
	Surface MeshSurface( std::uint32_t m )
	{
		const auto &mesh = g_pWorld->meshes[m];
		Surface surface;
		surface.index = m;
		surface.width = mesh.chartWidth;
		surface.height = mesh.chartHeight;
		surface.bumped = Bumped( mesh.material );
		surface.colourInLight = ( mesh.flags & gmxmap::MeshColourInLight ) != 0;
		surface.reflectivity = ReflectivityOf( mesh.material );
		surface.corner = g_pWorld->meshCorner[m];
		return surface;
	}

	void PlaceMesh( Surface &surface )
	{
		Surface whole;
		whole.width = surface.width;
		whole.height = surface.height;
		whole.bumped = surface.bumped;
		whole.colourInLight = surface.colourInLight;
		whole.corner = surface.corner;
		Allocate( whole, whole.Luxels() );
		std::vector<char> covered;
		PlaceMeshSamples( whole, g_pWorld->meshes[surface.index], covered );

		// only the covered luxels' samples are kept
		if ( surface.slots.empty() )
		{
			surface.slots.assign( surface.Luxels(), -1 );
			for ( int luxel = 0; luxel < surface.Luxels(); luxel++ )
			{
				if ( covered[luxel] )
				{
					surface.slots[luxel] = (std::int32_t)surface.luxels.size();
					surface.luxels.push_back( luxel );
				}
			}
		}
		Allocate( surface, (int)surface.luxels.size() );
		double lift = g_pWorld->meshLift[surface.index];
		for ( int sample = 0; sample < surface.samples; sample++ )
		{
			int luxel = surface.luxels[sample];
			surface.positions[sample] = whole.positions[luxel] + ToDVector( whole.normals[luxel] ) * lift;
			surface.normals[sample] = whole.normals[luxel];
			if ( surface.colourInLight )
				surface.colours[sample] = whole.colours[luxel];
			for ( int k = 0; k < NUM_BUMP_VECTS && surface.bumped; k++ )
				surface.bumpNormals[(std::size_t)sample * NUM_BUMP_VECTS + k] = whole.bumpNormals[(std::size_t)luxel * NUM_BUMP_VECTS + k];
		}
	}

	// A surface's samples' positions and normals, for as long as it's lit
	void Place( Surface &surface )
	{
		if ( surface.column )
			PlaceColumn( surface );
		else
			PlaceMesh( surface );
	}

	void Release( Surface &surface )
	{
		Drop( surface.positions );
		Drop( surface.normals );
		Drop( surface.bumpNormals );
		Drop( surface.colours );
	}

	// Places a surface once, for the luxels its triangles cover and its stray samples
	void ThreadMeasure( int iThread, int s )
	{
		Surface &surface = g_pWorld->surfaces[s];
		Place( surface );
		for ( int sample = 0; sample < surface.samples; sample++ )
		{
			// a ray from nowhere, or every way, would walk the whole scene
			const DVector &position = surface.positions[sample];
			const Vector &normal = surface.normals[sample];
			if ( !std::isfinite( position.x ) || !std::isfinite( position.y ) || !std::isfinite( position.z ) || !std::isfinite( normal.x ) ||
				!std::isfinite( normal.y ) || !std::isfinite( normal.z ) || normal.LengthSqr() < 0.5f )
				surface.stray.push_back( sample );
		}
		Release( surface );
	}

	// RunThreadsOnIndividual without its pacifier, for work in batches
	void RunQuietly( int count, ThreadWorkerFn fn )
	{
		SuppressPacifier( true );
		RunThreadsOnIndividual( count, false, fn );
		SuppressPacifier( false );
	}

	// vrad's pacifier over batches. RunThreadsOn starts that one again each run
	class Progress
	{
	public:
		explicit Progress( const char *name )
		{
			Msg( "%-20s ", name );
		}

		void To( double done )
		{
			int now = std::clamp( (int)( done * 40.0 ), drawn_, 40 );
			for ( ; drawn_ < now; )
			{
				drawn_++;
				if ( drawn_ % 4 == 0 )
					Msg( "%d", drawn_ / 4 );
				else if ( drawn_ != 40 )
					Msg( "." );
			}
		}

		void End()
		{
			To( 1.0 );
			Msg( "\n" );
		}

	private:
		int drawn_ = -1;
	};

	// the first surface of the batch the threads work on
	std::size_t g_BatchFirst = 0;

	void ThreadPlace( int iThread, int s )
	{
		Place( g_pWorld->surfaces[g_BatchFirst + s] );
	}

	void PlaceBatch( std::size_t first, std::size_t last )
	{
		g_BatchFirst = first;
		RunQuietly( (int)( last - first ), ThreadPlace );
	}

	// Calls f(first, last) for runs of surfaces of about BatchSamples samples in all, each run placed for it and let go after
	template <class F>
	void InBatches( const char *name, F f )
	{
		auto &surfaces = g_pWorld->surfaces;
		std::size_t total = 0, done = 0;
		for ( const auto &surface : surfaces )
			total += surface.samples;
		Progress progress( name );
		for ( std::size_t first = 0, last = 0; first < surfaces.size(); first = last )
		{
			std::size_t samples = 0;
			for ( last = first; last < surfaces.size() && ( last == first || samples + surfaces[last].samples <= BatchSamples ); last++ )
				samples += surfaces[last].samples;
			PlaceBatch( first, last );
			f( first, last );
			for ( std::size_t s = first; s < last; s++ )
				Release( surfaces[s] );
			done += samples;
			progress.To( total ? (double)done / total : 1.0 );
		}
		progress.End();
	}

	// ---- reading light back where a ray lands

	Vector TotalAt( const Surface &surface, int sample )
	{
		Vector light = surface.bounced.empty() ? Vector( 0, 0, 0 ) : surface.bounced[sample];
		if ( !surface.lit.empty() )
			light += surface.lit[sample];
		return light;
	}

	// Bilinear over the luxels, leaving out uncovered ones. u and v in luxels, centres at integers
	Vector LightAtLuxel( const Surface &surface, double u, double v )
	{
		u = std::clamp( u, 0.0, surface.width - 1.0 );
		v = std::clamp( v, 0.0, surface.height - 1.0 );
		int i = (std::min)( (int)u, surface.width - 2 ), j = (std::min)( (int)v, surface.height - 2 );
		i = (std::max)( i, 0 );
		j = (std::max)( j, 0 );
		double fu = u - i, fv = v - j;
		Vector sum( 0, 0, 0 );
		double weight = 0.0;
		for ( int k = 0; k < 4; k++ )
		{
			int x = (std::min)( i + ( k & 1 ), surface.width - 1 ), y = (std::min)( j + ( k >> 1 ), surface.height - 1 );
			int sample = surface.SlotOf( y * surface.width + x );
			if ( sample < 0 )
				continue;
			double w = ( k & 1 ? fu : 1.0 - fu ) * ( k >> 1 ? fv : 1.0 - fv );
			sum += TotalAt( surface, sample ) * (float)w;
			weight += w;
		}
		return weight > 0.0 ? sum * (float)( 1.0 / weight ) : sum;
	}

	// The light a triangle's surface holds at a point on it, and the surface's normal there
	bool LightOnTriangle( const Triangle &triangle, const DVector &point, Vector &light, Vector &normal )
	{
		if ( triangle.surface == None )
			return false;
		const Surface &surface = g_pWorld->surfaces[triangle.surface];
		if ( surface.column )
		{
			double u = ( point.x - surface.corner.x ) / g_pWorld->groundLuxelSize;
			double v = ( point.y - surface.corner.y ) / g_pWorld->groundLuxelSize;
			light = LightAtLuxel( surface, u, v );
			normal = GroundNormal( surface.index, point.x, point.y );
			return true;
		}
		const gmxmap::Vertex *v[3];
		DVector p[3];
		for ( int n = 0; n < 3; n++ )
		{
			v[n] = &g_pWorld->vertices[triangle.vertex[n]];
			p[n] = surface.corner + DVector( v[n]->position[0], v[n]->position[1], v[n]->position[2] );
		}
		DVector e1 = p[1] - p[0], e2 = p[2] - p[0], d = point - p[0];
		double d11 = e1.Dot( e1 ), d12 = e1.Dot( e2 ), d22 = e2.Dot( e2 ), d1 = d.Dot( e1 ), d2 = d.Dot( e2 );
		double denominator = d11 * d22 - d12 * d12;
		if ( fabs( denominator ) < 1e-12 )
			return false;
		double w1 = ( d22 * d1 - d12 * d2 ) / denominator, w2 = ( d11 * d2 - d12 * d1 ) / denominator, w0 = 1.0 - w1 - w2;
		double u = v[0]->luxel[0] * w0 + v[1]->luxel[0] * w1 + v[2]->luxel[0] * w2 - 0.5;
		double vv = v[0]->luxel[1] * w0 + v[1]->luxel[1] * w1 + v[2]->luxel[1] * w2 - 0.5;
		light = LightAtLuxel( surface, u, vv );
		normal = Unpacked( v[0]->normal ) * (float)w0 + Unpacked( v[1]->normal ) * (float)w1 + Unpacked( v[2]->normal ) * (float)w2;
		VectorNormalize( normal );
		return true;
	}

	// What four rays from points in a frame land on: the light they bring back, reflected, and whether each left the
	// world (missed) or hit the back of a surface (inside), and how far each went. They pass through the triangles with
	// id skip
	void Gather4( const DVector &frame, const FourRays &rays, float maxDistance, Vector out[4], bool missed[4], bool inside[4], int32 skip = -1,
		float distances[4] = nullptr )
	{
		TraceWorldResult result;
		g_TraceWorld.Trace4Rays( frame, rays, Four_Zeros, ReplicateX4( maxDistance ), &result, skip );
		for ( int k = 0; k < 4; k++ )
		{
			out[k].Init( 0, 0, 0 );
			missed[k] = false;
			inside[k] = false;
			if ( result.m_Result.HitIds[k] == -1 || !result.m_pEnv[k] )
			{
				missed[k] = true;
				continue;
			}
			int32 id = result.m_pEnv[k]->OptimizedTriangleList[result.m_Result.HitIds[k]].m_Data.m_IntersectData.m_nTriangleID;
			if ( id & TRACE_ID_STATICPROP )
				continue;
			const Triangle &triangle = g_pWorld->triangles[TriangleOfRayId( id )];
			Vector direction = rays.direction.Vec( k );
			float distance = SubFloat( result.m_Result.HitDistance, k );
			if ( distances )
				distances[k] = distance;
			DVector point = frame + ToDVector( rays.origin.Vec( k ) + direction * distance );
			Vector light, normal;
			if ( !LightOnTriangle( triangle, point, light, normal ) )
				continue;
			if ( DotProduct( normal, direction ) > 0.0f )
			{
				inside[k] = true;
				continue;
			}
			const Surface &surface = g_pWorld->surfaces[triangle.surface];
			VectorMultiply( light, surface.reflectivity, out[k] );
		}
	}

	std::vector<Vector> HemisphereSamples( int count )
	{
		std::vector<Vector> samples;
		HaltonSequenceGenerator_t first( 2 ), second( 3 );
		for ( int k = 0; k < count; k++ )
		{
			float u1 = first.NextValue(), u2 = second.NextValue();
			float r = sqrt( u1 ), phi = 2.0f * M_PI_F * u2;
			samples.push_back( Vector( r * cos( phi ), r * sin( phi ), sqrt( (std::max)( 1.0f - u1, 0.0f ) ) ) );
		}
		return samples;
	}

	// The light bounced onto a point facing normal: the mean of what cosine weighted rays bring back
	Vector GatherBounce( const DVector &point, const Vector &normal )
	{
		const auto &samples = g_pWorld->hemisphere;
		int rays = (int)samples.size();
		Vector tangent, binormal;
		VectorVectors( normal, tangent, binormal );
		DVector start = point + ToDVector( normal ) * SampleNudge;
		DVector frame = FrameOrigin( start );
		Vector local = ToLocal( start, frame );
		Vector sum( 0, 0, 0 );
		for ( int k = 0; k < rays; k += 4 )
		{
			FourRays four;
			four.origin.DuplicateVector( local );
			Vector directions[4];
			for ( int n = 0; n < 4; n++ )
			{
				const Vector &s = samples[(std::min)( k + n, rays - 1 )];
				directions[n] = tangent * s.x + binormal * s.y + normal * s.z;
			}
			four.direction.LoadAndSwizzle( directions[0], directions[1], directions[2], directions[3] );
			Vector light[4];
			bool missed[4], inside[4];
			Gather4( frame, four, MAX_TRACE_LENGTH, light, missed, inside );
			for ( int n = 0; n < 4 && k + n < rays; n++ )
				sum += light[n];
		}
		return sum * ( 1.0f / rays );
	}

	// ---- direct light

	// Adds the lights' light on up to four of a surface's samples, all in one frame
	void LightSamples( Surface &surface, const int *samples, int count, int iThread )
	{
		DVector frame = FrameOrigin( surface.positions[samples[0]] );
		Vector points[4], normals[NUM_BUMP_VECTS + 1][4];
		for ( int n = 0; n < 4; n++ )
		{
			int sample = samples[(std::min)( n, count - 1 )];
			points[n] = ToLocal( surface.positions[sample] + ToDVector( surface.normals[sample] ) * SampleNudge, frame );
			normals[0][n] = surface.normals[sample];
			for ( int k = 0; k < NUM_BUMP_VECTS && surface.bumped; k++ )
				normals[k + 1][n] = surface.bumpNormals[(std::size_t)sample * NUM_BUMP_VECTS + k];
		}
		FourVectors position;
		position.LoadAndSwizzle( points[0], points[1], points[2], points[3] );
		FourVectors fourNormals[NUM_BUMP_VECTS + 1];
		int maps = surface.Maps();
		for ( int k = 0; k < maps; k++ )
			fourNormals[k].LoadAndSwizzle( normals[k][0], normals[k][1], normals[k][2], normals[k][3] );

		for ( directlight_t *dl = activelights; dl != NULL; dl = dl->next )
		{
			SSE_sampleLightOutput_t out;
			GatherSampleLightSSE( frame, out, dl, -1, position, fourNormals, maps, iThread, 0, -1, 0.0f );
			auto &light = surface.direct[dl->light.style];
			if ( light.empty() )
				light.assign( (std::size_t)surface.samples * maps, Vector( 0, 0, 0 ) );
			for ( int n = 0; n < count; n++ )
			{
				float falloff = SubFloat( out.m_flFalloff, n );
				for ( int k = 0; k < maps; k++ )
					light[(std::size_t)k * surface.samples + samples[n]] += dl->light.intensity * ( falloff * SubFloat( out.m_flDot[k], n ) );
			}
		}
	}

	void ThreadDirect( int iThread, int s )
	{
		Surface &surface = g_pWorld->surfaces[g_BatchFirst + s];
		int batch[4];
		int count = 0;
		DVector frame;
		for ( int sample = 0; sample < surface.samples; sample++ )
		{
			DVector at = FrameOrigin( surface.positions[sample] );
			if ( count > 0 && ( count == 4 || at != frame ) )
			{
				LightSamples( surface, batch, count, iThread );
				count = 0;
			}
			frame = at;
			batch[count++] = sample;
		}
		if ( count > 0 )
			LightSamples( surface, batch, count, iThread );
	}

	void ThreadBounce( int iThread, int s )
	{
		Surface &surface = g_pWorld->surfaces[g_BatchFirst + s];
		surface.gathered.assign( surface.samples, Vector( 0, 0, 0 ) );
		for ( int sample = 0; sample < surface.samples; sample++ )
			surface.gathered[sample] = GatherBounce( surface.positions[sample], surface.normals[sample] );
	}

#ifdef GMX_VRAD_GPU
	// ---- light on the GPU

	// What the GPU's direct light leaves out: 3D skyboxes, texture shadows and quake lights
	bool GpuLightsAll()
	{
		if ( ( num_sky_cameras > 0 && !g_bNoSkyRecurse ) || g_bTextureShadows )
			return false;
		for ( directlight_t *dl = activelights; dl != NULL; dl = dl->next )
		{
			if ( dl->light.type == emit_quakelight )
				return false;
		}
		return true;
	}

	// The active lights by style, as the GPU has them
	void GpuLights( std::map<int, std::vector<gmxgpu::Light>> &lights, std::map<int, std::vector<float>> &directions )
	{
		for ( directlight_t *dl = activelights; dl != NULL; dl = dl->next )
		{
			gmxgpu::Light light{};
			auto &rays = directions[dl->light.style];
			light.directionFirst = (std::uint32_t)( rays.size() / 4 );
			auto addRay = [&]( Vector way, float reach ) {
				rays.insert( rays.end(), { way.x, way.y, way.z, reach } );
				light.directionCount++;
			};
			switch ( dl->light.type )
			{
			case emit_skylight:
			{
				light.type = gmxgpu::LightType::Sun;
				// GatherSampleSkyLightSSE's rays
				float extent = dl->m_bHasSunAngularExtent ? dl->m_flSunAngularExtent : g_SunAngularExtent;
				int count = 1;
				if ( extent > 0.0f )
				{
					count = g_nSunSamplesAreaLight;
					if ( do_fast )
						count /= 4;
				}
				DirectionalSampler_t sampler;
				for ( int d = 0; d < count; d++ )
				{
					Vector delta = dl->light.normal * -MAX_TRACE_LENGTH;
					if ( d )
						delta += sampler.NextValue() * ( MAX_TRACE_LENGTH * extent );
					float reach = VectorNormalize( delta );
					addRay( delta, reach );
				}
				break;
			}
			case emit_skyambient:
			{
				light.type = gmxgpu::LightType::SkyAmbient;
				// GatherSampleAmbientSkySSE's rays
				int count = NUMVERTEXNORMALS;
				if ( do_fast )
					count /= 4;
				else
					count *= g_flSkySampleScale;
				DirectionalSampler_t sampler;
				for ( int d = 0; d < count; d++ )
					addRay( -sampler.NextValue(), MAX_TRACE_LENGTH );
				break;
			}
			case emit_point:
				light.type = gmxgpu::LightType::Point;
				break;
			case emit_spotlight:
				light.type = gmxgpu::LightType::Spot;
				break;
			default:
				light.type = gmxgpu::LightType::Surface;
				break;
			}
			for ( int k = 0; k < 3; k++ )
			{
				light.origin[k] = dl->m_vWorldOrigin[k];
				light.normal[k] = dl->light.normal[k];
				light.intensity[k] = dl->light.intensity[k];
			}
			light.capDistance = dl->m_flCapDist;
			light.exponent = dl->light.exponent;
			light.constantAttenuation = dl->light.constant_attn;
			light.linearAttenuation = dl->light.linear_attn;
			light.quadraticAttenuation = dl->light.quadratic_attn;
			light.stopdot = dl->light.stopdot;
			light.stopdot2 = dl->light.stopdot2;
			light.startFade = dl->m_flStartFadeDistance;
			light.endFade = dl->m_flEndFadeDistance;
			lights[dl->light.style].push_back( light );
		}
	}

	struct Gpu
	{
		std::unique_ptr<gmxgpu::Tracer> tracer;
		// whether it lights directly too (GpuLightsAll), and the lights by style
		bool direct = false;
		std::map<int, std::vector<gmxgpu::Light>> lights;
		std::map<int, std::vector<float>> directions;
		// by surface, its first sample in the light buffer
		std::vector<std::uint32_t> lightOffset;
		std::size_t lightSamples = 0;
		// the stray samples' places in the light buffer, in order, and by each the bounce samples before it
		std::vector<std::uint32_t> stray;
		std::vector<std::uint32_t> strayAfter;
		std::vector<float> hemisphere;

		// The surface a place in the light buffer is in
		std::size_t SurfaceAt( std::size_t at ) const
		{
			return std::upper_bound( lightOffset.begin(), lightOffset.end(), at ) - lightOffset.begin() - 1;
		}

		// A bounce sample's place in the light buffer. The stray samples aren't bounce samples
		std::size_t PlaceOf( std::size_t sample ) const
		{
			return sample + ( std::upper_bound( strayAfter.begin(), strayAfter.end(), sample ) - strayAfter.begin() );
		}
	};

	// Bounce samples first to first + count, their surfaces placed for it
	void GpuSamples( const Gpu &gpu, std::size_t first, std::size_t count, gmxgpu::Sample *out )
	{
		auto &surfaces = g_pWorld->surfaces;
		std::size_t at = gpu.PlaceOf( first );
		std::size_t from = gpu.SurfaceAt( at ), to = gpu.SurfaceAt( gpu.PlaceOf( first + count - 1 ) ) + 1;
		PlaceBatch( from, to );
		auto stray = std::lower_bound( gpu.stray.begin(), gpu.stray.end(), (std::uint32_t)at );
		std::size_t s = from;
		for ( std::size_t n = 0; n < count; n++, at++ )
		{
			while ( stray != gpu.stray.end() && *stray == at )
			{
				at++;
				stray++;
			}
			while ( at >= gpu.lightOffset[s] + surfaces[s].samples )
				s++;
			const auto &surface = surfaces[s];
			int sample = (int)( at - gpu.lightOffset[s] );
			for ( int k = 0; k < 3; k++ )
			{
				out[n].position[k] = surface.positions[sample][k];
				out[n].normal[k] = surface.normals[sample][k];
			}
		}
		for ( s = from; s < to; s++ )
			Release( surfaces[s] );
	}

	std::unique_ptr<Gpu> MakeGpu()
	{
		auto &world = *g_pWorld;
		std::string why;
		auto gpu = std::make_unique<Gpu>();
		gpu->tracer = gmxgpu::Tracer::Create( why );
		if ( !gpu->tracer )
		{
			Msg( "GMX: no GPU (%s), lighting on the CPU\n", why.c_str() );
			return nullptr;
		}
		Msg( "GMX: lighting on %s\n", gpu->tracer->DeviceName().c_str() );
		gpu->direct = GpuLightsAll();
		if ( gpu->direct )
			GpuLights( gpu->lights, gpu->directions );

		std::vector<gmxgpu::LookupTriangle> lookupTriangles( world.triangles.size() );
		for ( std::size_t t = 0; t < world.triangles.size(); t++ )
		{
			lookupTriangles[t].surface = world.triangles[t].surface;
			for ( int n = 0; n < 3; n++ )
				lookupTriangles[t].vertex[n] = world.triangles[t].vertex[n];
		}
		std::vector<gmxgpu::LookupSurface> surfaces( world.surfaces.size() );
		std::size_t chartLuxels = 0;
		for ( const auto &surface : world.surfaces )
		{
			chartLuxels += surface.Luxels();
			gpu->lightSamples += surface.samples;
		}
		if ( gpu->lightSamples > 0xFFFFFFFFull / 3 || chartLuxels >= 0xFFFFFFFFull )
		{
			Msg( "GMX: too many luxels for the GPU, lighting on the CPU\n" );
			return nullptr;
		}
		std::vector<std::uint32_t> slots;
		slots.reserve( chartLuxels );
		std::uint32_t sampleOffset = 0;
		for ( std::size_t s = 0; s < world.surfaces.size(); s++ )
		{
			const auto &surface = world.surfaces[s];
			auto &out = surfaces[s];
			out.slotOffset = (std::uint32_t)slots.size();
			out.width = surface.width;
			out.height = surface.height;
			out.column = surface.column;
			for ( int k = 0; k < 3; k++ )
			{
				out.corner[k] = surface.corner[k];
				out.reflectivity[k] = surface.reflectivity[k];
			}
			out.luxelSize = (float)world.groundLuxelSize;
			for ( int luxel = 0; luxel < surface.Luxels(); luxel++ )
			{
				int sample = surface.SlotOf( luxel );
				slots.push_back( sample < 0 ? gmxgpu::None : sampleOffset + (std::uint32_t)sample );
			}
			gpu->lightOffset.push_back( sampleOffset );
			for ( int sample : surface.stray )
			{
				gpu->strayAfter.push_back( sampleOffset + (std::uint32_t)sample - (std::uint32_t)gpu->stray.size() );
				gpu->stray.push_back( sampleOffset + (std::uint32_t)sample );
			}
			sampleOffset += (std::uint32_t)surface.samples;
		}
		if ( !gpu->stray.empty() )
			Warning( "GMX: %zu luxels have no position or normal, and take no bounced light\n", gpu->stray.size() );
		std::vector<gmxgpu::LookupVertex> vertices( world.vertices.size() );
		for ( std::size_t v = 0; v < world.vertices.size(); v++ )
		{
			vertices[v].luxel[0] = world.vertices[v].luxel[0];
			vertices[v].luxel[1] = world.vertices[v].luxel[1];
			Vector normal = Unpacked( world.vertices[v].normal );
			for ( int k = 0; k < 3; k++ )
				vertices[v].normal[k] = normal[k];
		}
		for ( const auto &h : world.hemisphere )
			gpu->hemisphere.insert( gpu->hemisphere.end(), { h.x, h.y, h.z } );
		try
		{
			gpu->tracer->SetScene( world.traced, lookupTriangles, surfaces, vertices, slots );
			// the GPU holds them from here
			Drop( world.traced );
			if ( world.bounces > 0 )
			{
				const Gpu *at = gpu.get();
				gpu->tracer->SetSamples( gpu->lightSamples - gpu->stray.size(),
					[at]( std::size_t first, std::size_t count, gmxgpu::Sample *out ) { GpuSamples( *at, first, count, out ); } );
			}
		}
		catch ( const std::exception &e )
		{
			Msg( "GMX: the GPU can't hold the scene (%s), lighting on the CPU\n", e.what() );
			return nullptr;
		}
		return gpu;
	}

	// The light on every sample, for the GPU to read where rays land. Throws where the GPU fails
	void GpuSetLight( Gpu &gpu )
	{
		gpu.tracer->SetLight( gpu.lightSamples, [&gpu]( std::size_t first, std::size_t count, float *out ) {
			auto &surfaces = g_pWorld->surfaces;
			std::size_t s = gpu.SurfaceAt( first ), at = first;
			for ( std::size_t n = 0; n < count; n++, at++ )
			{
				while ( at >= gpu.lightOffset[s] + surfaces[s].samples )
					s++;
				Vector total = TotalAt( surfaces[s], (int)( at - gpu.lightOffset[s] ) );
				out[n * 3] = total.x;
				out[n * 3 + 1] = total.y;
				out[n * 3 + 2] = total.z;
			}
		} );
	}

	// A bounce on the GPU into each surface's bounced light. False when the GPU failed, part way through
	bool GpuGather( Gpu &gpu )
	{
		auto &world = *g_pWorld;
		try
		{
			GpuSetLight( gpu );
			// the GPU has the light it bounces, so the bounce goes over it
			for ( auto &surface : world.surfaces )
				surface.bounced.assign( surface.samples, Vector( 0, 0, 0 ) );
			gpu.tracer->Gather( gpu.hemisphere, (float)SampleNudge, MAX_TRACE_LENGTH, [&gpu, &world]( std::size_t i, const float *light ) {
				std::size_t at = gpu.PlaceOf( i ), s = gpu.SurfaceAt( at );
				world.surfaces[s].bounced[at - gpu.lightOffset[s]].Init( light[0], light[1], light[2] );
			} );
		}
		catch ( const std::exception &e )
		{
			Msg( "GMX: the GPU failed (%s), lighting on the CPU\n", e.what() );
			return false;
		}
		return true;
	}


	// Direct light on the GPU into the placed surfaces' direct light, a million or so samples at a time. False when the GPU
	// fails
	bool GpuDirect( Gpu &gpu, std::size_t first, std::size_t last )
	{
		const std::size_t Batch = 1 << 20;
		auto &world = *g_pWorld;
		for ( std::size_t s = first; s < last; s++ )
		{
			auto &surface = world.surfaces[s];
			surface.direct.clear();
			for ( const auto &style : gpu.lights )
				surface.direct[style.first].assign( (std::size_t)surface.samples * surface.Maps(), Vector( 0, 0, 0 ) );
		}

		std::vector<gmxgpu::DirectSample> samples;
		std::vector<std::pair<std::uint32_t, int>> placed;
		auto flush = [&]() {
			for ( const auto &style : gpu.lights )
			{
				gpu.tracer->SetLights( style.second, gpu.directions[style.first] );
				auto lit = gpu.tracer->Direct( samples, g_bSoftenCosine, EQUAL_EPSILON, DIST_EPSILON );
				for ( std::size_t i = 0; i < placed.size(); i++ )
				{
					auto [s, sample] = placed[i];
					auto &surface = world.surfaces[s];
					auto &light = surface.direct[style.first];
					for ( int k = 0; k < surface.Maps(); k++ )
					{
						const float *c = &lit[i * 12 + k * 3];
						light[(std::size_t)k * surface.samples + sample] += Vector( c[0], c[1], c[2] );
					}
				}
			}
			samples.clear();
			placed.clear();
		};
		try
		{
			for ( std::size_t s = first; s < last; s++ )
			{
				const auto &surface = world.surfaces[s];
				for ( int index = 0; index < surface.samples; index++ )
				{
					gmxgpu::DirectSample sample{};
					DVector at = surface.positions[index] + ToDVector( surface.normals[index] ) * SampleNudge;
					for ( int k = 0; k < 3; k++ )
					{
						sample.position[k] = at[k];
						sample.normals[0][k] = surface.normals[index][k];
					}
					sample.maps = surface.Maps();
					for ( int b = 0; b < NUM_BUMP_VECTS && surface.bumped; b++ )
					{
						for ( int k = 0; k < 3; k++ )
							sample.normals[b + 1][k] = surface.bumpNormals[(std::size_t)index * NUM_BUMP_VECTS + b][k];
					}
					samples.push_back( sample );
					placed.push_back( { (std::uint32_t)s, index } );
					if ( samples.size() == Batch )
						flush();
				}
			}
			if ( !samples.empty() )
				flush();
		}
		catch ( const std::exception &e )
		{
			Msg( "GMX: the GPU failed (%s), lighting on the CPU\n", e.what() );
			for ( std::size_t s = first; s < last; s++ )
				world.surfaces[s].direct.clear();
			return false;
		}
		return true;
	}
#else
	struct Gpu
	{
	};
#endif

	// The batch's direct light, on the GPU while it lasts
	void DirectBatch( std::size_t first, std::size_t last, std::unique_ptr<Gpu> &gpu )
	{
#ifdef GMX_VRAD_GPU
		if ( gpu && gpu->direct )
		{
			if ( GpuDirect( *gpu, first, last ) )
				return;
			gpu.reset();
		}
#endif
		NeedCpuTracer();
		g_BatchFirst = first;
		RunQuietly( (int)( last - first ), ThreadDirect );
	}

	// ---- instances

	matrix3x4_t InstanceMatrix( const gmxmap::Instance &instance, const DVector &frame )
	{
		Quaternion q( instance.rotation[0], instance.rotation[1], instance.rotation[2], instance.rotation[3] );
		matrix3x4_t m;
		QuaternionMatrix( q, Vector( 0, 0, 0 ), m );
		for ( int r = 0; r < 3; r++ )
		{
			for ( int c = 0; c < 3; c++ )
				m[r][c] *= instance.scale;
			m[r][3] = (float)( instance.origin[r] - frame[r] );
		}
		return m;
	}

	InstanceModel *ModelOf( std::uint32_t model )
	{
		if ( model >= g_pWorld->models.size() || g_pWorld->models[model].kind != gmxmap::StudioModel )
			return nullptr;
		const auto &name = g_pWorld->strings[g_pWorld->models[model].name];
		auto &slot = g_pWorld->instanceModels[name];
		if ( slot )
			return slot->loaded ? slot.get() : nullptr;
		slot = std::make_unique<InstanceModel>();
		if ( !LoadStudioModel( name.c_str(), slot->mdl ) )
			return nullptr;
		slot->hdr = (studiohdr_t *)slot->mdl.Base();
		if ( !LoadVTXFile( name.c_str(), slot->hdr, slot->vtx ) )
			return nullptr;
		// the vertex data, read once here: its cache isn't safe on threads
		for ( int body = 0; body < slot->hdr->numbodyparts; body++ )
		{
			mstudiobodyparts_t *part = slot->hdr->pBodypart( body );
			for ( int m = 0; m < part->nummodels; m++ )
			{
				mstudiomodel_t *studioModel = part->pModel( m );
				for ( int mesh = 0; mesh < studioModel->nummeshes; mesh++ )
					studioModel->pMesh( mesh )->GetVertexData( slot->hdr );
			}
		}
		slot->loaded = true;
		return slot.get();
	}

	// Calls f(position, normal) for each of the model's vertices in the instance's frame, in INSTANCE_LIGHT's order
	template <class F>
	void ForEachVertex( InstanceModel &model, const matrix3x4_t &m, F f )
	{
		for ( int body = 0; body < model.hdr->numbodyparts; body++ )
		{
			mstudiobodyparts_t *part = model.hdr->pBodypart( body );
			for ( int sm = 0; sm < part->nummodels; sm++ )
			{
				mstudiomodel_t *studioModel = part->pModel( sm );
				for ( int mesh = 0; mesh < studioModel->nummeshes; mesh++ )
				{
					mstudiomesh_t *studioMesh = studioModel->pMesh( mesh );
					const mstudio_meshvertexdata_t *data = studioMesh->GetVertexData( model.hdr );
					for ( int v = 0; v < studioMesh->numvertices; v++ )
					{
						Vector position, normal;
						VectorTransform( *data->Position( v ), m, position );
						VectorRotate( *data->Normal( v ), m, normal );
						VectorNormalize( normal );
						f( position, normal );
					}
				}
			}
		}
	}

	// Hands add each of an instance's triangles in the world, when it casts shadows
	template <class F>
	void InstanceTriangles( std::uint32_t i, F add )
	{
		const auto &instance = g_pWorld->instances[i];
		InstanceModel *model = g_pWorld->instanceModel[i];
		if ( !model || !( instance.flags & gmxmap::InstanceCastsShadows ) )
			return;
		DVector origin( instance.origin[0], instance.origin[1], instance.origin[2] );
		matrix3x4_t m = InstanceMatrix( instance, DVector( 0, 0, 0 ) );
		for ( int r = 0; r < 3; r++ )
			m[r][3] = 0.0f;
		OptimizedModel::FileHeader_t *vtx = (OptimizedModel::FileHeader_t *)model->vtx.Base();
		for ( int body = 0; body < model->hdr->numbodyparts; body++ )
		{
			OptimizedModel::BodyPartHeader_t *vtxPart = vtx->pBodyPart( body );
			mstudiobodyparts_t *part = model->hdr->pBodypart( body );
			for ( int sm = 0; sm < part->nummodels; sm++ )
			{
				// the root LOD's strips
				OptimizedModel::ModelLODHeader_t *lod = vtxPart->pModel( sm )->pLOD( 0 );
				mstudiomodel_t *studioModel = part->pModel( sm );
				for ( int mesh = 0; mesh < studioModel->nummeshes; mesh++ )
				{
					mstudiomesh_t *studioMesh = studioModel->pMesh( mesh );
					const mstudio_meshvertexdata_t *data = studioMesh->GetVertexData( model->hdr );
					OptimizedModel::MeshHeader_t *vtxMesh = lod->pMesh( mesh );
					for ( int g = 0; g < vtxMesh->numStripGroups; g++ )
					{
						OptimizedModel::StripGroupHeader_t *group = vtxMesh->pStripGroup( g );
						for ( int k = 0; k + 2 < group->numIndices; k += 3 )
						{
							DVector world[3];
							for ( int n = 0; n < 3; n++ )
							{
								int index = *group->pIndex( k + n );
								Vector local;
								VectorTransform( *data->Position( group->pVertex( index )->origMeshVertID ), m, local );
								world[n] = origin + ToDVector( local );
							}
							add( world[0], world[1], world[2] );
						}
					}
				}
			}
		}
	}

	// As ComputeDirectLightingAtPoint: the lights without a style, each from a point pushed toward it, through the
	// instance's own triangles as through a static prop's
	Vector InstanceDirect( const DVector &frame, const Vector &position, const Vector &normal, int iThread, std::uint32_t instance )
	{
		Vector color( 0, 0, 0 );
		for ( directlight_t *dl = activelights; dl != NULL; dl = dl->next )
		{
			if ( dl->light.style )
				continue;
			Vector adjusted = position;
			if ( dl->light.type == emit_skyambient )
				adjusted += normal * 4.0f;
			else
			{
				Vector toward = dl->light.type == emit_skylight ? -dl->light.normal : ToLocal( dl->m_vWorldOrigin, frame ) - position;
				VectorNormalize( toward );
				adjusted += toward * 4.0f;
			}
			FourVectors position4, normal4;
			position4.DuplicateVector( adjusted );
			normal4.DuplicateVector( normal );
			SSE_sampleLightOutput_t out;
			GatherSampleLightSSE( frame, out, dl, -1, position4, &normal4, 1, iThread, GATHERLFLAGS_FORCE_FAST, (int)instance, 0.0f );
			color += dl->light.intensity * ( SubFloat( out.m_flFalloff, 0 ) * SubFloat( out.m_flDot[0], 0 ) );
		}
		return color;
	}

	// As ComputeIndirectLightingAtPoint with force_fast, which vrad lights static props' vertices with: rays from the
	// point in DirectionalSampler_t's directions in front of the normal, the light where they land times the surface's
	// reflectivity and 1 / (1 + (distance / 128)^2), summed and divided by the sum of their dots. Rays that leave the
	// world bring nothing: the sky's ambient light is direct light. They pass through the triangles with id skip
	Vector InstanceIndirect( const DVector &frame, const Vector &position, const Vector &normal, int32 skip )
	{
		int count = NUMVERTEXNORMALS / 4;
		DirectionalSampler_t sampler;
		std::vector<Vector> directions;
		float totalDot = 0.0f;
		for ( int j = 0; j < count; j++ )
		{
			Vector direction = sampler.NextValue();
			float dot = DotProduct( normal, direction );
			if ( dot <= EQUAL_EPSILON )
				continue;
			totalDot += dot;
			directions.push_back( direction );
		}
		Vector sum( 0, 0, 0 );
		for ( std::size_t k = 0; k < directions.size(); k += 4 )
		{
			FourRays four;
			four.origin.DuplicateVector( position );
			Vector ways[4];
			for ( std::size_t n = 0; n < 4; n++ )
				ways[n] = directions[(std::min)( k + n, directions.size() - 1 )];
			four.direction.LoadAndSwizzle( ways[0], ways[1], ways[2], ways[3] );
			Vector light[4];
			bool missed[4], inside[4];
			float distances[4] = {};
			Gather4( frame, four, MAX_TRACE_LENGTH, light, missed, inside, skip, distances );
			for ( std::size_t n = 0; n < 4 && k + n < directions.size(); n++ )
			{
				if ( missed[n] )
					continue;
				float scaled = distances[n] / 128.0f;
				sum += light[n] * ( 1.0f / ( 1.0f + scaled * scaled ) );
			}
		}
		return totalDot > 0.0f ? sum * ( 1.0f / totalDot ) : sum;
	}

	void ThreadInstance( int iThread, int i )
	{
		InstanceModel *model = g_pWorld->instanceModel[i];
		const auto &instance = g_pWorld->instances[i];
		if ( !model || ( instance.flags & gmxmap::InstanceNoVertexLight ) )
			return;
		DVector origin( instance.origin[0], instance.origin[1], instance.origin[2] );
		DVector frame = FrameOrigin( origin );
		matrix3x4_t m = InstanceMatrix( instance, frame );
		auto &light = g_pWorld->instanceLight[i];
		ForEachVertex( *model, m, [&]( const Vector &position, const Vector &normal ) {
			Vector color = InstanceDirect( frame, position, normal, iThread, (std::uint32_t)i );
			if ( g_pWorld->bounces > 0 )
				color += InstanceIndirect( frame, position, normal, TRACE_ID_STATICPROP | (int32)i );
			light.push_back( color );
		} );
	}

	// ---- ambient samples

	// Whether a point is inside something: more than two of six rays from it hit the backs of surfaces
	bool InSolid( const DVector &point )
	{
		DVector frame = FrameOrigin( point );
		FourRays four;
		four.origin.DuplicateVector( ToLocal( point, frame ) );
		static const Vector axes[8] = { Vector( 1, 0, 0 ), Vector( -1, 0, 0 ), Vector( 0, 1, 0 ), Vector( 0, -1, 0 ), Vector( 0, 0, 1 ),
			Vector( 0, 0, -1 ), Vector( 0, 0, 1 ), Vector( 0, 0, -1 ) };
		int backs = 0;
		for ( int k = 0; k < 8; k += 4 )
		{
			four.direction.LoadAndSwizzle( axes[k], axes[k + 1], axes[k + 2], axes[k + 3] );
			Vector light[4];
			bool missed[4], inside[4];
			Gather4( frame, four, MAX_TRACE_LENGTH, light, missed, inside );
			for ( int n = 0; n < 4 && k + n < 6; n++ )
				backs += inside[n] ? 1 : 0;
		}
		return backs > 2;
	}

	struct AmbientPoint
	{
		DVector position;
		Vector cube[6];
	};

	std::vector<AmbientPoint> g_AmbientPoints;

	// Where the ambient samples go, leaving out those under the ground
	std::vector<DVector> AmbientPlaces()
	{
		const auto &world = g_pWorld->world;
		std::vector<DVector> points;
		// over the ground
		for ( std::uint32_t c = 0; c < g_pWorld->columns.size(); c++ )
		{
			const auto &record = g_pWorld->columns[c];
			double step = gmxmap::GroundAmbientStep( world );
			int steps = (int)std::lround( world.tileSize / step );
			for ( int j = 0; j < steps; j++ )
			{
				for ( int i = 0; i < steps; i++ )
				{
					double x = record.index[0] * world.tileSize + ( i + 0.5 ) * step;
					double y = record.index[1] * world.tileSize + ( j + 0.5 ) * step;
					double ground = HeightIn( c, x, y );
					for ( double above : gmxmap::GroundAmbientHeights )
						points.push_back( DVector( x, y, ground + above ) );
				}
			}
		}
		// in each tile, where its content is: a sample in each cell of a TileAmbientSpacing grid that a triangle's box reaches,
		// and in the cell at each instance's middle
		int cells = (std::max)( 1, (int)std::lround( world.tileSize / TileAmbientSpacing ) );
		std::vector<bool> marked( (std::size_t)cells * cells * cells );
		for ( const auto &tile : g_pWorld->tiles )
		{
			if ( !tile.meshCount && !tile.instanceCount )
				continue;
			DVector corner = TileCorner( tile );
			std::fill( marked.begin(), marked.end(), false );
			auto mark = [&]( const DVector &low, const DVector &high ) {
				int from[3], to[3];
				for ( int axis = 0; axis < 3; axis++ )
				{
					from[axis] = std::clamp( (int)std::floor( ( low[axis] - corner[axis] ) / TileAmbientSpacing ), 0, cells - 1 );
					to[axis] = std::clamp( (int)std::floor( ( high[axis] - corner[axis] ) / TileAmbientSpacing ), 0, cells - 1 );
				}
				for ( int z = from[2]; z <= to[2]; z++ )
					for ( int y = from[1]; y <= to[1]; y++ )
						for ( int x = from[0]; x <= to[0]; x++ )
							marked[( (std::size_t)z * cells + y ) * cells + x] = true;
			};
			DVector reach( TileAmbientSpacing * 0.5, TileAmbientSpacing * 0.5, TileAmbientSpacing * 0.5 );
			for ( std::uint32_t m = tile.meshFirst; m < tile.meshFirst + tile.meshCount; m++ )
			{
				const auto &mesh = g_pWorld->meshes[m];
				for ( std::uint32_t k = 0; k + 2 < mesh.indexCount; k += 3 )
				{
					DVector low( 1e300, 1e300, 1e300 ), high( -1e300, -1e300, -1e300 );
					for ( int n = 0; n < 3; n++ )
					{
						const float *p = g_pWorld->vertices[mesh.vertexFirst + g_pWorld->indices[mesh.indexFirst + k + n]].position;
						AddPointToBounds( corner + DVector( p[0], p[1], p[2] ), low, high );
					}
					mark( low - reach, high + reach );
				}
			}
			for ( std::uint32_t i = tile.instanceFirst; i < tile.instanceFirst + tile.instanceCount; i++ )
			{
				const auto &instance = g_pWorld->instances[i];
				const auto &model = g_pWorld->models[instance.model];
				DVector middle( instance.origin[0], instance.origin[1],
					instance.origin[2] + ( model.boundsMin[2] + model.boundsMax[2] ) * 0.5 * instance.scale );
				mark( middle, middle );
			}
			for ( int z = 0; z < cells; z++ )
				for ( int y = 0; y < cells; y++ )
					for ( int x = 0; x < cells; x++ )
					{
						if ( marked[( (std::size_t)z * cells + y ) * cells + x] )
							points.push_back( corner + DVector( ( x + 0.5 ) * TileAmbientSpacing, ( y + 0.5 ) * TileAmbientSpacing,
								( z + 0.5 ) * TileAmbientSpacing ) );
					}
		}
		points.erase( std::remove_if( points.begin(), points.end(),
						  []( const DVector &point ) {
							  double ground;
							  return GroundHeight( point.x, point.y, ground ) && point.z < ground;
						  } ),
			points.end() );
		points.shrink_to_fit();
		return points;
	}

	void ThreadAmbient( int iThread, int s )
	{
		AmbientPoint &ambient = g_AmbientPoints[s];
		// found solid already
		if ( ambient.position.z < -1e299 )
			return;
		if ( InSolid( ambient.position ) )
		{
			ambient.position.z = -1e300;
			return;
		}
		DVector frame = FrameOrigin( ambient.position );
		Vector local = ToLocal( ambient.position, frame );
		Vector radiance[NUMVERTEXNORMALS];
		for ( int k = 0; k < NUMVERTEXNORMALS; k += 4 )
		{
			FourRays four;
			four.origin.DuplicateVector( local );
			Vector directions[4];
			for ( int n = 0; n < 4; n++ )
				directions[n] = g_anorms[(std::min)( k + n, NUMVERTEXNORMALS - 1 )];
			four.direction.LoadAndSwizzle( directions[0], directions[1], directions[2], directions[3] );
			Vector light[4];
			bool missed[4], inside[4];
			Gather4( frame, four, MAX_TRACE_LENGTH, light, missed, inside );
			for ( int n = 0; n < 4 && k + n < NUMVERTEXNORMALS; n++ )
				radiance[k + n] = missed[n] ? g_pWorld->skyAmbient : light[n];
		}
		// as ComputeAmbientFromSphericalSamples
		static const Vector box[6] = { Vector( 1, 0, 0 ), Vector( -1, 0, 0 ), Vector( 0, 1, 0 ), Vector( 0, -1, 0 ), Vector( 0, 0, 1 ),
			Vector( 0, 0, -1 ) };
		for ( int j = 0; j < 6; j++ )
		{
			float total = 0.0f;
			ambient.cube[j].Init();
			for ( int k = 0; k < NUMVERTEXNORMALS; k++ )
			{
				float c = DotProduct( g_anorms[k], box[j] );
				if ( c > 0.0f )
				{
					total += c;
					ambient.cube[j] += radiance[k] * c;
				}
			}
			ambient.cube[j] *= 1.0f / total;
		}
	}

#ifdef GMX_VRAD_GPU
	// ThreadAmbient on the GPU, after GpuSetLight. False when the GPU fails
	bool GpuAmbient( Gpu &gpu )
	{
		std::vector<std::array<double, 3>> points;
		std::vector<std::size_t> which;
		for ( std::size_t s = 0; s < g_AmbientPoints.size(); s++ )
		{
			const auto &position = g_AmbientPoints[s].position;
			if ( position.z < -1e299 )
				continue;
			points.push_back( { position.x, position.y, position.z } );
			which.push_back( s );
		}
		std::vector<float> directions;
		for ( int k = 0; k < NUMVERTEXNORMALS; k++ )
			directions.insert( directions.end(), { g_anorms[k].x, g_anorms[k].y, g_anorms[k].z } );
		const float sky[3] = { g_pWorld->skyAmbient.x, g_pWorld->skyAmbient.y, g_pWorld->skyAmbient.z };
		std::vector<float> cubes;
		std::vector<char> inside;
		try
		{
			cubes = gpu.tracer->Ambient( points, directions, sky, MAX_TRACE_LENGTH, inside );
		}
		catch ( const std::exception &e )
		{
			Msg( "GMX: the GPU failed (%s), lighting on the CPU\n", e.what() );
			return false;
		}
		for ( std::size_t i = 0; i < which.size(); i++ )
		{
			auto &ambient = g_AmbientPoints[which[i]];
			if ( inside[i] )
				ambient.position.z = -1e300;
			for ( int j = 0; j < 6; j++ )
				ambient.cube[j].Init( cubes[i * 18 + j * 3], cubes[i * 18 + j * 3 + 1], cubes[i * 18 + j * 3 + 2] );
		}
		return true;
	}
#endif

	gmxmap::ColorRGBExp32 Packed( const Vector &light )
	{
		ColorRGBExp32 color;
		VectorToColorRGBExp32( light, color );
		gmxmap::ColorRGBExp32 out;
		memcpy( &out, &color, sizeof( out ) );
		return out;
	}

	// by cell, z then y then x, its samples
	using AmbientCells = std::map<std::tuple<int, int, int>, std::vector<gmxmap::AmbientSample>>;

	void CollectAmbient( AmbientCells &cells )
	{
		const double size = g_pWorld->world.tileSize;
		for ( const auto &ambient : g_AmbientPoints )
		{
			if ( ambient.position.z < -1e299 )
				continue;
			int index[3];
			gmxmap::AmbientSample sample{};
			for ( int axis = 0; axis < 3; axis++ )
			{
				index[axis] = (int)floor( ambient.position[axis] / size );
				double within = ( ambient.position[axis] - index[axis] * size ) / size * 65536.0;
				sample.position[axis] = (std::uint16_t)std::clamp( (int)within, 0, 65535 );
			}
			for ( int j = 0; j < 6; j++ )
				sample.cube[j] = Packed( ambient.cube[j] );
			cells[{ index[2], index[1], index[0] }].push_back( sample );
		}
	}

	void SetAmbient( AmbientCells &cells )
	{
		auto &out = g_pWorld->ambient;
		out = {};
		for ( auto &[key, samples] : cells )
		{
			gmxmap::AmbientCell cell{ { std::get<2>( key ), std::get<1>( key ), std::get<0>( key ) }, (std::uint32_t)out.samples.size(),
				(std::uint32_t)samples.size() };
			out.cells.push_back( cell );
			out.samples.insert( out.samples.end(), samples.begin(), samples.end() );
			Drop( samples );
		}
	}

	// Up-facing mesh faces this close over the ground, as a road or a floor lies on it, shade the ground under them
	constexpr double BuriedHeight = 64.0;

	// The columns' luxels under such faces. The ground there is in their shade, and filtering spreads it past their edges,
	// so these take their light from the nearest ones not under one (FillBuried)
	void MarkBuried()
	{
		auto &world = *g_pWorld;
		const double size = world.world.tileSize, step = world.groundLuxelSize;
		for ( auto &surface : world.surfaces )
		{
			if ( surface.column )
				surface.buried.assign( surface.Luxels(), 0 );
		}
		for ( std::uint32_t m = 0; m < world.tileMeshes; m++ )
		{
			const auto &mesh = world.meshes[m];
			DVector corner = world.meshCorner[m];
			for ( std::uint32_t k = 0; k + 2 < mesh.indexCount; k += 3 )
			{
				DVector p[3];
				for ( int n = 0; n < 3; n++ )
				{
					const auto &v = world.vertices[mesh.vertexFirst + world.indices[mesh.indexFirst + k + n]];
					p[n] = corner + DVector( v.position[0], v.position[1], v.position[2] );
				}
				DVector e1 = p[1] - p[0], e2 = p[2] - p[0];
				DVector normal( e1.y * e2.z - e1.z * e2.y, e1.z * e2.x - e1.x * e2.z, e1.x * e2.y - e1.y * e2.x );
				double length = normal.Length();
				if ( !( length > 0.0 ) || normal.z / length < 0.5 )
					continue;
				double denominator = ( p[1].y - p[2].y ) * ( p[0].x - p[2].x ) + ( p[2].x - p[1].x ) * ( p[0].y - p[2].y );
				double minX = (std::min)( { p[0].x, p[1].x, p[2].x } ), maxX = (std::max)( { p[0].x, p[1].x, p[2].x } );
				double minY = (std::min)( { p[0].y, p[1].y, p[2].y } ), maxY = (std::max)( { p[0].y, p[1].y, p[2].y } );
				for ( int cy = (int)floor( minY / size ); cy <= (int)floor( maxY / size ); cy++ )
				{
					for ( int cx = (int)floor( minX / size ); cx <= (int)floor( maxX / size ); cx++ )
					{
						auto found = world.columnAt.find( { cx, cy } );
						if ( found == world.columnAt.end() || world.columnSurface[found->second] == None )
							continue;
						auto &surface = world.surfaces[world.columnSurface[found->second]];
						int i0 = (std::max)( (int)ceil( ( minX - surface.corner.x ) / step ), 0 );
						int i1 = (std::min)( (int)floor( ( maxX - surface.corner.x ) / step ), surface.width - 1 );
						int j0 = (std::max)( (int)ceil( ( minY - surface.corner.y ) / step ), 0 );
						int j1 = (std::min)( (int)floor( ( maxY - surface.corner.y ) / step ), surface.height - 1 );
						for ( int j = j0; j <= j1; j++ )
						{
							for ( int i = i0; i <= i1; i++ )
							{
								double x = surface.corner.x + i * step, y = surface.corner.y + j * step;
								double w0 = ( ( p[1].y - p[2].y ) * ( x - p[2].x ) + ( p[2].x - p[1].x ) * ( y - p[2].y ) ) / denominator;
								double w1 = ( ( p[2].y - p[0].y ) * ( x - p[2].x ) + ( p[0].x - p[2].x ) * ( y - p[2].y ) ) / denominator;
								double w2 = 1.0 - w0 - w1;
								if ( w0 < -1e-9 || w1 < -1e-9 || w2 < -1e-9 )
									continue;
								int luxel = j * surface.width + i;
								double over = w0 * p[0].z + w1 * p[1].z + w2 * p[2].z - HeightIn( surface.index, x, y );
								if ( over >= -1.0 && over <= BuriedHeight )
									surface.buried[luxel] = 1;
							}
						}
					}
				}
			}
		}
	}

	// A buried luxel and its neighbours one step nearer the luxels that aren't, in the order they're filled: outward from
	// those, a ring at a time
	std::vector<std::pair<int, std::vector<int>>> FillOrder( const Surface &surface )
	{
		std::vector<std::pair<int, std::vector<int>>> order;
		if ( surface.buried.empty() )
			return order;
		int luxels = surface.Luxels();
		std::vector<int> ring( luxels, -1 );
		std::vector<int> frontier;
		for ( int luxel = 0; luxel < luxels; luxel++ )
		{
			if ( !surface.buried[luxel] )
			{
				ring[luxel] = 0;
				frontier.push_back( luxel );
			}
		}
		const int steps[4][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 } };
		for ( int r = 1; !frontier.empty(); r++ )
		{
			std::vector<int> next;
			for ( int from : frontier )
			{
				int x = from % surface.width, y = from / surface.width;
				for ( const auto &step : steps )
				{
					int nx = x + step[0], ny = y + step[1];
					if ( nx < 0 || ny < 0 || nx >= surface.width || ny >= surface.height )
						continue;
					int to = ny * surface.width + nx;
					if ( ring[to] != -1 )
						continue;
					ring[to] = r;
					next.push_back( to );
				}
			}
			for ( int luxel : next )
			{
				std::vector<int> sources;
				int x = luxel % surface.width, y = luxel / surface.width;
				for ( const auto &step : steps )
				{
					int nx = x + step[0], ny = y + step[1];
					if ( nx >= 0 && ny >= 0 && nx < surface.width && ny < surface.height && ring[ny * surface.width + nx] == r - 1 )
						sources.push_back( ny * surface.width + nx );
				}
				order.push_back( { luxel, std::move( sources ) } );
			}
			frontier = std::move( next );
		}
		return order;
	}

	void FillBuried( const std::vector<std::pair<int, std::vector<int>>> &order, std::vector<Vector> &light )
	{
		for ( const auto &[luxel, sources] : order )
		{
			Vector sum( 0, 0, 0 );
			for ( int source : sources )
				sum += light[source];
			light[luxel] = sum * ( 1.0f / (float)sources.size() );
		}
	}

	// Hands add each triangle that blocks light, with its id and colour for the ray tracer: the ground's and the tiles'
	// meshes', each with its Triangle, then the instances', without
	template <class F>
	void ForEachBlocker( F add )
	{
		auto &world = *g_pWorld;
		const Vector color( 1, 1, 1 ), fullCoverage( 1, 0, 0 );
		int32 id = 0;

		// the ground, its holes left out
		const auto &w = world.world;
		for ( std::uint32_t c = 0; c < world.columns.size(); c++ )
		{
			const auto &record = world.columns[c];
			int cells = (int)w.samplesPerColumn - 1;
			Triangle triangle{ world.columnSurface[c], { None, None, None } };
			auto at = [&]( int i, int j ) {
				return DVector( record.index[0] * w.tileSize + i * w.heightSpacing, record.index[1] * w.tileSize + j * w.heightSpacing,
					SampleHeight( c, i, j ) );
			};
			for ( int j = 0; j < cells; j++ )
			{
				for ( int i = 0; i < cells; i++ )
				{
					if ( IsHole( c, i, j ) )
						continue;
					add( &triangle, id++, at( i, j ), at( i + 1, j ), at( i + 1, j + 1 ), color );
					add( &triangle, id++, at( i, j ), at( i + 1, j + 1 ), at( i, j + 1 ), color );
				}
			}
		}

		// the tiles' meshes that block light
		for ( std::uint32_t t = 0; t < world.tiles.size(); t++ )
		{
			const auto &tile = world.tiles[t];
			DVector corner = TileCorner( tile );
			for ( std::uint32_t m = tile.meshFirst; m < tile.meshFirst + tile.meshCount; m++ )
			{
				const auto &mesh = world.meshes[m];
				if ( !BlocksLight( mesh ) )
					continue;
				for ( std::uint32_t k = 0; k + 2 < mesh.indexCount; k += 3 )
				{
					Triangle triangle{ world.meshSurface[m], {} };
					DVector p[3];
					for ( int n = 0; n < 3; n++ )
					{
						triangle.vertex[n] = mesh.vertexFirst + world.indices[mesh.indexFirst + k + n];
						const auto &v = world.vertices[triangle.vertex[n]];
						p[n] = corner + DVector( v.position[0], v.position[1], v.position[2] );
					}
					add( &triangle, id++, p[0], p[1], p[2], color );
				}
			}
		}

		// the instances, by their models' root LOD
		for ( std::uint32_t i = 0; i < world.instances.size(); i++ )
		{
			InstanceTriangles( i, [&]( const DVector &a, const DVector &b, const DVector &c ) {
				add( nullptr, TRACE_ID_STATICPROP | (int32)i, a, b, c, fullCoverage );
			} );
		}
	}

	bool g_bCpuTracer = false;

	// The CPU's ray tracer, built the first time anything traces on the CPU
	void NeedCpuTracer()
	{
		if ( g_bCpuTracer )
			return;
		g_bCpuTracer = true;
		ForEachBlocker( []( const Triangle *triangle, int32 id, const DVector &a, const DVector &b, const DVector &c, const Vector &color ) {
			g_TraceWorld.AddTriangle( triangle ? RayIdOf( (std::uint32_t)id ) : id, a, b, c, color );
		} );
		Msg( "Setting up ray-trace acceleration structure... " );
		double start = Plat_FloatTime();
		g_TraceWorld.SetupAccelerationStructure();
		Msg( "Done (%.2f seconds)\n", Plat_FloatTime() - start );
	}

	// ---- writing

	gmxmap::Lightmap LightmapOf( const Surface &surface )
	{
		gmxmap::Lightmap out;
		out.width = (std::uint16_t)surface.width;
		out.height = (std::uint16_t)surface.height;
		out.bumped = surface.bumped;
		// style 0 first, then the others, at most four
		std::vector<int> styles = { 0 };
		// a style's lights that light none of it leave it out
		for ( const auto &[style, light] : surface.direct )
		{
			if ( style != 0 && std::any_of( light.begin(), light.end(), []( const Vector &v ) { return v.x + v.y + v.z > 1e-3f; } ) )
				styles.push_back( style );
		}
		if ( styles.size() > MAXLIGHTMAPS )
		{
			Warning( "GMX: a lightmap has %d light styles, only %d are kept\n", (int)styles.size(), MAXLIGHTMAPS );
			styles.resize( MAXLIGHTMAPS );
		}
		int luxels = surface.Luxels();
		auto fill = FillOrder( surface );
		std::vector<Vector> light( luxels );
		for ( std::size_t s = 0; s < styles.size(); s++ )
		{
			out.styles[s] = (std::uint8_t)styles[s];
			auto found = surface.direct.find( styles[s] );
			for ( int k = 0; k < surface.Maps(); k++ )
			{
				std::fill( light.begin(), light.end(), Vector( 0, 0, 0 ) );
				for ( int sample = 0; sample < surface.samples; sample++ )
				{
					Vector &at = light[surface.LuxelOf( sample )];
					if ( found != surface.direct.end() )
						at = found->second[(std::size_t)k * surface.samples + sample];
					// bounced light falls the same way on every bump direction
					if ( styles[s] == 0 && !surface.bounced.empty() )
						at += surface.bounced[sample];
					if ( surface.colourInLight )
						at *= surface.colours[sample];
				}
				FillBuried( fill, light );
				for ( int luxel = 0; luxel < luxels; luxel++ )
					out.luxels.push_back( Packed( light[luxel] ) );
			}
		}
		return out;
	}

	std::vector<gmxmap::WorldLight> WorldLights()
	{
		std::vector<gmxmap::WorldLight> out;
		for ( directlight_t *dl = activelights; dl != NULL; dl = dl->next )
		{
			gmxmap::WorldLight light{};
			for ( int axis = 0; axis < 3; axis++ )
			{
				light.origin[axis] = dl->m_vWorldOrigin[axis];
				light.intensity[axis] = dl->light.intensity[axis] / 255.0f;
				light.normal[axis] = dl->light.normal[axis];
			}
			light.type = dl->light.type;
			light.style = dl->light.style;
			light.stopdot = dl->light.stopdot;
			light.stopdot2 = dl->light.stopdot2;
			light.exponent = dl->light.exponent;
			light.radius = dl->light.radius;
			light.constantAttn = dl->light.constant_attn;
			light.linearAttn = dl->light.linear_attn;
			light.quadraticAttn = dl->light.quadratic_attn;
			out.push_back( light );
		}
		return out;
	}

	// The map with its new lighting, written over the file
	void Write( gmxmap::Lightmaps &&lightmaps )
	{
		auto &world = *g_pWorld;
		auto lumps = std::move( world.map.lumps );
		bool compress = world.world.lightCompression == gmxmap::LzmaLight;
		auto set = [&]( int ldr, int hdr, gmxmap::Bytes data ) {
			auto &lump = lumps[g_bHDR ? hdr : ldr];
			lump.data = std::move( data );
			lump.compress = compress;
		};
		set( gmxmap::LightmapsLump, gmxmap::LightmapsHdrLump, gmxmap::WriteLightmaps( lightmaps ) );
		lightmaps = {};
		gmxmap::InstanceLight instanceLight( world.instances.size() );
		for ( std::size_t i = 0; i < world.instances.size(); i++ )
		{
			for ( const auto &light : world.instanceLight[i] )
				instanceLight[i].push_back( Packed( light ) );
			Drop( world.instanceLight[i] );
		}
		set( gmxmap::InstanceLightLump, gmxmap::InstanceLightHdrLump, gmxmap::WriteInstanceLight( instanceLight ) );
		Drop( instanceLight );
		set( gmxmap::AmbientLump, gmxmap::AmbientHdrLump, gmxmap::WriteAmbient( world.ambient ) );
		set( gmxmap::WorldLightsLump, gmxmap::WorldLightsHdrLump, gmxmap::BytesOf( WorldLights() ) );
		// the other dynamic range's lumps stay as they were, packed again
		for ( int lump = gmxmap::LightmapsLump; lump <= gmxmap::WorldLightsHdrLump; lump++ )
			lumps[lump].compress = compress;
		// the lumps hold all of this too
		Drop( world.triangles );
		Drop( world.vertices );
		Drop( world.indices );
		Drop( world.samples );
		Drop( world.instanceModel );
		world.instanceModels.clear();

		gmxmap::Bytes out;
		std::string error;
		if ( !gmxmap::Rewrite( world.file, lumps, out, &error ) )
			Error( "GMX: %s: %s\n", world.path.c_str(), error.c_str() );
		FILE *file = fopen( world.path.c_str(), "wb" );
		if ( !file || fwrite( out.data(), 1, out.size(), file ) != out.size() )
			Error( "GMX: can't write %s\n", world.path.c_str() );
		fclose( file );
		Msg( "GMX: wrote %s lighting into %s, %.1f MB\n", g_bHDR ? "HDR" : "LDR", world.path.c_str(), out.size() / 1048576.0 );
	}
}

bool GmxLoadMap( const char *pFilename )
{
	gmxmap::Bytes file;
	FILE *in = fopen( pFilename, "rb" );
	if ( !in )
		return false;
	fseek( in, 0, SEEK_END );
	file.resize( (std::size_t)ftell( in ) );
	fseek( in, 0, SEEK_SET );
	bool read = fread( file.data(), 1, file.size(), in ) == file.size();
	fclose( in );
	if ( !read || !gmxmap::HasDirectory( file.data(), file.size() ) )
		return false;

	g_pWorld = new World;
	auto &world = *g_pWorld;
	world.path = pFilename;
	world.file = std::move( file );
	std::string error;
	if ( !gmxmap::Load( world.file.data(), world.file.size(), world.map, &error ) )
		Error( "GMX: %s: %s\n", pFilename, error.c_str() );
	auto worlds = Records<gmxmap::World>( gmxmap::WorldLump );
	if ( worlds.size() != 1 )
		Error( "GMX: %s has no WORLD record\n", pFilename );
	world.world = worlds[0];
	if ( world.world.lighting != gmxmap::Lightmapped )
		Error( "GMX: %s isn't lightmapped (lighting %u)\n", pFilename, world.world.lighting );
	world.groundLuxelSize = world.world.groundLuxelSize > 0.0f ? world.world.groundLuxelSize : gmxmap::DefaultGroundLuxelSize;
	if ( !gmxmap::ReadStrings( world.map.lumps[gmxmap::StringsLump].data, world.strings, &error ) )
		Error( "GMX: %s: %s\n", pFilename, error.c_str() );
	world.tiles = Records<gmxmap::Tile>( gmxmap::TilesLump );
	world.vertices = Records<gmxmap::Vertex>( gmxmap::VerticesLump );
	world.indices = Records<std::uint32_t>( gmxmap::IndicesLump );
	world.meshes = Records<gmxmap::Mesh>( gmxmap::MeshesLump );
	world.models = Records<gmxmap::Model>( gmxmap::ModelsLump );
	world.instances = Records<gmxmap::Instance>( gmxmap::InstancesLump );
	world.materials = Records<gmxmap::Material>( gmxmap::MaterialsLump );

	const auto &columnLump = world.map.lumps[gmxmap::ColumnsLump].data;
	world.columns.resize( world.world.columnCount );
	if ( world.world.columnCount && columnLump.size() < world.world.columnCount * sizeof( gmxmap::Column ) )
		Error( "GMX: %s: COLUMNS is cut short\n", pFilename );
	if ( world.world.columnCount )
		memcpy( world.columns.data(), columnLump.data(), world.world.columnCount * sizeof( gmxmap::Column ) );
	world.samples.resize( world.columns.size() );
	for ( std::uint32_t c = 0; c < world.columns.size(); c++ )
	{
		if ( !gmxmap::ReadColumnSamples( columnLump, world.columns[c].dataOffset, world.world.samplesPerColumn, world.samples[c], &error ) )
			Error( "GMX: %s: %s\n", pFilename, error.c_str() );
		world.columnAt[{ world.columns[c].index[0], world.columns[c].index[1] }] = c;
	}

	world.tileMeshes = (std::uint32_t)world.meshes.size();
	world.meshCorner.assign( world.meshes.size(), DVector( 0, 0, 0 ) );
	world.meshLift.assign( world.meshes.size(), 0.0f );
	for ( std::uint32_t t = 0; t < world.tiles.size(); t++ )
	{
		for ( std::uint32_t m = 0; m < world.tiles[t].meshCount && world.tiles[t].meshFirst + m < world.meshes.size(); m++ )
			world.meshCorner[world.tiles[t].meshFirst + m] = TileCorner( world.tiles[t] );
	}
	// the LOD nodes' meshes, lit like the tiles' and never traced: they stand for them
	auto lodMeshes = Records<gmxmap::Mesh>( gmxmap::LodMeshesLump );
	for ( const auto &node : Records<gmxmap::LodNode>( gmxmap::LodNodesLump ) )
	{
		double width = ldexp( world.world.tileSize, (int)node.level );
		for ( std::uint32_t m = node.meshFirst; m < node.meshFirst + node.meshCount && m < lodMeshes.size(); m++ )
		{
			world.meshes.push_back( lodMeshes[m] );
			world.meshCorner.push_back( DVector( node.index[0] * width, node.index[1] * width, node.index[2] * width ) );
			world.meshLift.push_back( node.error );
		}
	}

	world.bounces = (int)(std::min)( numbounce, MaxBounces );
	world.bounceRays = (std::max)( 4, (int)( ( do_fast ? BounceRays / 4 : BounceRays ) * g_flSkySampleScale ) );
	world.hemisphere = HemisphereSamples( world.bounceRays );
	Msg( "GMX map: %d tiles, %d columns, %d meshes, %d instances, ground luxels every %g units\n", (int)world.tiles.size(),
		(int)world.columns.size(), (int)world.meshes.size(), (int)world.instances.size(), world.groundLuxelSize );
	return true;
}

bool GmxIsMap()
{
	return g_pWorld != nullptr;
}

void GmxAddRayTraceGeometry()
{
	auto &world = *g_pWorld;
	world.columnSurface.assign( world.columns.size(), None );
	world.meshSurface.assign( world.meshes.size(), None );
	for ( std::uint32_t c = 0; c < world.columns.size(); c++ )
	{
		world.columnSurface[c] = (std::uint32_t)world.surfaces.size();
		world.surfaces.push_back( ColumnSurface( c ) );
	}
	for ( std::uint32_t m = 0; m < world.meshes.size(); m++ )
	{
		if ( world.meshes[m].chartWidth > 0 && world.meshes[m].chartHeight > 0 )
		{
			world.meshSurface[m] = (std::uint32_t)world.surfaces.size();
			world.surfaces.push_back( MeshSurface( m ) );
		}
	}
	RunThreadsOnIndividual( (int)world.surfaces.size(), true, ThreadMeasure );
	MarkBuried();

	world.instanceModel.assign( world.instances.size(), nullptr );
	world.instanceLight.assign( world.instances.size(), {} );
	for ( std::uint32_t i = 0; i < world.instances.size(); i++ )
		world.instanceModel[i] = ModelOf( world.instances[i].model );
	ForEachBlocker( [&world]( const Triangle *triangle, int32 id, const DVector &a, const DVector &b, const DVector &c, const Vector & ) {
		if ( !triangle )
		{
			TraceOnGpu( a, b, c, None );
			return;
		}
		if ( world.triangles.size() >= MaxTriangles )
			Error( "GMX: more than %zu triangles to trace\n", MaxTriangles );
		TraceOnGpu( a, b, c, (std::uint32_t)id );
		world.triangles.push_back( *triangle );
	} );

	Msg( "GMX: %d surfaces, %d triangles to trace\n", (int)world.surfaces.size(), (int)world.triangles.size() );
}

void GmxLightAndWrite()
{
	auto &world = *g_pWorld;
	for ( directlight_t *dl = activelights; dl != NULL; dl = dl->next )
	{
		if ( dl->light.type == emit_skyambient )
			world.skyAmbient = dl->light.intensity;
	}

	std::unique_ptr<Gpu> gpu;
#ifdef GMX_VRAD_GPU
	if ( !g_bGmxNoGpu )
		gpu = MakeGpu();
#endif

	double start = Plat_FloatTime();
	InBatches( "Direct:", [&gpu]( std::size_t first, std::size_t last ) {
		DirectBatch( first, last, gpu );
		for ( std::size_t s = first; s < last; s++ )
		{
			auto &surface = g_pWorld->surfaces[s];
			auto found = surface.direct.find( 0 );
			if ( found != surface.direct.end() )
				surface.lit.assign( found->second.begin(), found->second.begin() + surface.samples );
			surface.direct.clear();
		}
	} );
	Msg( "GMX: direct light in %.1f s\n", Plat_FloatTime() - start );
	double last = 0.0;
	for ( int bounce = 0; bounce < world.bounces; bounce++ )
	{
		start = Plat_FloatTime();
#ifdef GMX_VRAD_GPU
		if ( gpu && !GpuGather( *gpu ) )
		{
			gpu.reset();
			// it went over the bounce before, so they start again
			for ( auto &surface : world.surfaces )
				Drop( surface.bounced );
			bounce = -1;
			last = 0.0;
			continue;
		}
#endif
		if ( !gpu )
		{
			NeedCpuTracer();
			InBatches( "Bounce:", []( std::size_t first, std::size_t last ) {
				g_BatchFirst = first;
				RunQuietly( (int)( last - first ), ThreadBounce );
			} );
			for ( auto &surface : world.surfaces )
			{
				surface.bounced.swap( surface.gathered );
				Drop( surface.gathered );
			}
		}
		Vector total( 0, 0, 0 );
		for ( const auto &surface : world.surfaces )
		{
			for ( const auto &light : surface.bounced )
				total += light;
		}
		double sum = total.x + total.y + total.z;
		Msg( "GMX: bounce %d in %.1f s, %.0f bounced in all\n", bounce + 1, Plat_FloatTime() - start, sum );
		// another bounce would add next to nothing
		if ( fabs( sum - last ) <= BounceSettled * sum )
			break;
		last = sum;
	}

	start = Plat_FloatTime();
	for ( std::uint32_t i = 0; i < world.instances.size(); i++ )
	{
		if ( world.instanceModel[i] && !( world.instances[i].flags & gmxmap::InstanceNoVertexLight ) )
		{
			NeedCpuTracer();
			break;
		}
	}
	RunThreadsOnIndividual( (int)world.instances.size(), true, ThreadInstance );
	Msg( "GMX: instances in %.1f s\n", Plat_FloatTime() - start );

	start = Plat_FloatTime();
	auto places = AmbientPlaces();
#ifdef GMX_VRAD_GPU
	if ( gpu )
	{
		try
		{
			GpuSetLight( *gpu );
		}
		catch ( const std::exception &e )
		{
			Msg( "GMX: the GPU failed (%s), lighting on the CPU\n", e.what() );
			gpu.reset();
		}
	}
#endif
	AmbientCells cells;
	Progress progress( "Ambient:" );
	for ( std::size_t first = 0; first < places.size(); first += BatchSamples )
	{
		std::size_t count = (std::min)( BatchSamples, places.size() - first );
		g_AmbientPoints.assign( count, AmbientPoint{} );
		for ( std::size_t n = 0; n < count; n++ )
			g_AmbientPoints[n].position = places[first + n];
		bool lit = false;
#ifdef GMX_VRAD_GPU
		if ( gpu )
		{
			lit = GpuAmbient( *gpu );
			if ( !lit )
				gpu.reset();
		}
#endif
		if ( !lit )
		{
			NeedCpuTracer();
			RunQuietly( (int)count, ThreadAmbient );
		}
		CollectAmbient( cells );
		progress.To( (double)( first + count ) / places.size() );
	}
	progress.End();
	Drop( g_AmbientPoints );
	SetAmbient( cells );
	Msg( "GMX: %d ambient samples in %.1f s\n", (int)world.ambient.samples.size(), Plat_FloatTime() - start );
	Drop( places );
	cells = {};

	// the lightmaps, each surface's direct light lit again with its bump maps and styles, and let go as it's written
	start = Plat_FloatTime();
	gmxmap::Lightmaps lightmaps;
	lightmaps.columns.resize( world.columns.size() );
	lightmaps.meshes.resize( world.meshes.size() );
	InBatches( "Lightmaps:", [&gpu, &lightmaps]( std::size_t first, std::size_t last ) {
		DirectBatch( first, last, gpu );
		for ( std::size_t s = first; s < last; s++ )
		{
			auto &surface = g_pWorld->surfaces[s];
			( surface.column ? lightmaps.columns : lightmaps.meshes )[surface.index] = LightmapOf( surface );
			surface.direct.clear();
			Drop( surface.lit );
			Drop( surface.bounced );
			Drop( surface.slots );
			Drop( surface.luxels );
			Drop( surface.buried );
		}
	} );
	Drop( world.surfaces );
	Msg( "GMX: lightmaps in %.1f s\n", Plat_FloatTime() - start );
	gpu.reset();

	Write( std::move( lightmaps ) );
}
