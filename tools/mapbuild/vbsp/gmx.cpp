// GMX helpers for vbsp: local origins for far geometry, double matrices

#include "vbsp.h"
#include "vphysics_interface.h"
#include "gmxbsplib.h"
#include <string>

DVector EntityOrigin( entity_t *pEntity )
{
	DVector origin;
	GetDVectorForKey( pEntity, "origin", origin );
	return origin;
}

bool g_bGMXFarPaths = false;

DVector GMXLocalOrigin( const DVector &p )
{
	if ( IsInStockWorld( p ) )
		return DVector( 0, 0, 0 );

	// integers. Moving the geometry by whole units moves the origin by the same amount
	return DVector( floor( p.x ), floor( p.y ), floor( p.z ) );
}

// From the box's center
DVector GMXLocalOrigin( const DVector &mins, const DVector &maxs )
{
	return GMXLocalOrigin( ( mins + maxs ) * 0.5 );
}

// Same as brushbsp.cpp's PointInsideBrush
DVector PointNearSides( CMapFile *pMap, side_t *sides, int numsides )
{
	DVector insidePoint( 0, 0, 0 );

	bool bInside = false;
	for ( int k = 0; k < 4 && !bInside; k++ )
	{
		bInside = true;
		for ( int i = 0; i < numsides; i++ )
		{
			plane_t *plane = &pMap->mapplanes[sides[i].planenum];
			double d = DotProduct( plane->normal, insidePoint ) - plane->dist;
			if ( d < 0 )
			{
				bInside = false;
				insidePoint -= d * plane->normal;
			}
		}
	}
	return insidePoint;
}

// mathlib's AngleMatrix and VectorTransform in double
void DAngleMatrix( const QAngle &angles, const DVector &origin, DMatrix3x4 &mat )
{
	double sp = sin( DEG2RAD( (double)angles[PITCH] ) ), cp = cos( DEG2RAD( (double)angles[PITCH] ) );
	double sy = sin( DEG2RAD( (double)angles[YAW] ) ), cy = cos( DEG2RAD( (double)angles[YAW] ) );
	double sr = sin( DEG2RAD( (double)angles[ROLL] ) ), cr = cos( DEG2RAD( (double)angles[ROLL] ) );

	mat.m[0][0] = cp * cy;
	mat.m[1][0] = cp * sy;
	mat.m[2][0] = -sp;

	double crcy = cr * cy, crsy = cr * sy, srcy = sr * cy, srsy = sr * sy;
	mat.m[0][1] = sp * srcy - crsy;
	mat.m[1][1] = sp * srsy + crcy;
	mat.m[2][1] = sr * cp;

	mat.m[0][2] = sp * crcy + srsy;
	mat.m[1][2] = sp * crsy - srcy;
	mat.m[2][2] = cr * cp;

	mat.m[0][3] = origin.x;
	mat.m[1][3] = origin.y;
	mat.m[2][3] = origin.z;
}

DVector DMatrixRotate( const DVector &in, const DMatrix3x4 &mat )
{
	return DVector(
		in.x * mat.m[0][0] + in.y * mat.m[0][1] + in.z * mat.m[0][2],
		in.x * mat.m[1][0] + in.y * mat.m[1][1] + in.z * mat.m[1][2],
		in.x * mat.m[2][0] + in.y * mat.m[2][1] + in.z * mat.m[2][2] );
}

DVector DMatrixTransform( const DVector &in, const DMatrix3x4 &mat )
{
	return DMatrixRotate( in, mat ) + DVector( mat.m[0][3], mat.m[1][3], mat.m[2][3] );
}

// mathlib's TransformAABB in double
void DTransformAABB( const DMatrix3x4 &mat, const DVector &minsIn, const DVector &maxsIn, DVector &minsOut, DVector &maxsOut )
{
	DVector localCenter = ( minsIn + maxsIn ) * 0.5;
	DVector localExtents = maxsIn - localCenter;
	DVector worldCenter = DMatrixTransform( localCenter, mat );
	DVector newExtents(
		fabs( localExtents.x * mat.m[0][0] ) + fabs( localExtents.y * mat.m[0][1] ) + fabs( localExtents.z * mat.m[0][2] ),
		fabs( localExtents.x * mat.m[1][0] ) + fabs( localExtents.y * mat.m[1][1] ) + fabs( localExtents.z * mat.m[1][2] ),
		fabs( localExtents.x * mat.m[2][0] ) + fabs( localExtents.y * mat.m[2][1] ) + fabs( localExtents.z * mat.m[2][2] ) );
	minsOut = worldCenter - newExtents;
	maxsOut = worldCenter + newExtents;
}

// polylib's base windings reach 65536 from the plane's foot point. That covers a box of half size
// 18724 around the local origin. Bigger boxes, only past the stock world, get the winding scaled up
void GrowBaseWinding( winding_t *w, const DVector &normal, double dist, double halfSize )
{
	const double reach = MAX_COORD_INTEGER * 4;
	if ( !w || halfSize * 3.5 <= reach )
		return;

	double k = 2.0;
	while ( reach * k < halfSize * 3.5 )
		k *= 2.0;

	DVector org = normal * dist;
	for ( int i = 0; i < w->numpoints; i++ )
	{
		w->p[i] = org + ( w->p[i] - org ) * k;
	}
}

double BoxHalfSize( const DVector &mins, const DVector &maxs )
{
	DVector size = ( maxs - mins ) * 0.5;
	return max( max( size.x, size.y ), size.z );
}

// The local origin for a set of map brushes
DVector BrushesLocalOrigin( mapbrush_t **ppBrushes, int nCount )
{
	DVector mins, maxs;
	ClearBounds( mins, maxs );
	for ( int i = 0; i < nCount; i++ )
	{
		if ( ppBrushes[i]->mins.x > ppBrushes[i]->maxs.x )
			continue;
		AddPointToBounds( ppBrushes[i]->mins, mins, maxs );
		AddPointToBounds( ppBrushes[i]->maxs, mins, maxs );
	}
	if ( mins.x > maxs.x )
		return DVector( 0, 0, 0 );
	return GMXLocalOrigin( mins, maxs );
}

DVector BrushesLocalOrigin( int start, int end )
{
	CUtlVector<mapbrush_t *> brushes;
	for ( int i = start; i < end; i++ )
		brushes.AddToTail( &g_MainMap->mapbrushes[i] );
	return BrushesLocalOrigin( brushes.Base(), brushes.Count() );
}

//-----------------------------------------------------------------------------
// The stock lumps: narrowing from the double internals. A GMX writer replaces this
//-----------------------------------------------------------------------------
CUtlVector<DBounds> g_NodeBoundsD;
CUtlVector<DBounds> g_LeafBoundsD;
CUtlVector<DBounds> g_ModelBoundsD;

dplane_t NarrowPlane( const plane_t &plane )
{
	dplane_t dp;
	dp.normal = ToVector( plane.normal );
	dp.dist = (vec_t)plane.dist;
	dp.type = plane.type;
	return dp;
}

// Stock converts float to short straight. Past +-32767 it clamps
static short NarrowShort( double v )
{
	return (short)clamp( (float)v, -32767.0f, 32767.0f );
}

void NarrowShortBounds( const DVector &mins, const DVector &maxs, short *outMins, short *outMaxs )
{
	for ( int i = 0; i < 3; i++ )
	{
		outMins[i] = NarrowShort( mins[i] );
		outMaxs[i] = NarrowShort( maxs[i] );
	}
}

//-----------------------------------------------------------------------------
// -gmxdump <file>: the double internals as text, for checking them (the far test)
//-----------------------------------------------------------------------------
char g_szGMXDump[MAX_PATH] = { 0 };

extern IPhysicsCollision *physcollision;
extern CUtlVector<DVector> s_DetailOriginsD;
extern CUtlVector<DVector> s_StaticPropOriginsD;
extern DVector s_CubemapOriginsD[];
extern DVector g_ClipPortalVertsD[];
extern CUtlVector<DVector> s_StaticPropLightingOriginsD;

static void DumpVec( FILE *fp, const DVector &v )
{
	fprintf( fp, " %.17g %.17g %.17g", v.x, v.y, v.z );
}

void WriteGMXDump()
{
	if ( !g_szGMXDump[0] )
		return;

	FILE *fp = fopen( g_szGMXDump, "w" );
	if ( !fp )
	{
		Warning( "Can't write %s\n", g_szGMXDump );
		return;
	}

	fprintf( fp, "planes %d\n", g_MainMap->nummapplanes );
	for ( int i = 0; i < g_MainMap->nummapplanes; i++ )
	{
		const plane_t &p = g_MainMap->mapplanes[i];
		fprintf( fp, "%d", i );
		DumpVec( fp, p.normal );
		fprintf( fp, " %.17g %d\n", p.dist, p.type );
	}

	fprintf( fp, "vertexes %d\n", numvertexes );
	for ( int i = 0; i < numvertexes; i++ )
	{
		fprintf( fp, "%d", i );
		DumpVec( fp, g_DVertexes[i] );
		fprintf( fp, "\n" );
	}

	// plane, side, texinfo, then the vertex numbers
	fprintf( fp, "faces %d\n", numfaces );
	for ( int i = 0; i < numfaces; i++ )
	{
		const dface_t &f = dfaces[i];
		fprintf( fp, "%d %d %d %d", i, f.planenum, f.side, f.texinfo );
		for ( int j = 0; j < f.numedges; j++ )
		{
			int e = dsurfedges[f.firstedge + j];
			fprintf( fp, " %d", e >= 0 ? dedges[e].v[0] : dedges[-e].v[1] );
		}
		fprintf( fp, "\n" );
	}

	SyncTexInfoD();
	fprintf( fp, "texinfo %d\n", g_TexInfoD.Count() );
	for ( int i = 0; i < g_TexInfoD.Count(); i++ )
	{
		const dtexinfo_t &t = g_TexInfoD[i];
		fprintf( fp, "%d", i );
		for ( int j = 0; j < 2; j++ )
			for ( int k = 0; k < 4; k++ )
				fprintf( fp, " %.17g", t.textureVecsTexelsPerWorldUnits[j][k] );
		for ( int j = 0; j < 2; j++ )
			for ( int k = 0; k < 4; k++ )
				fprintf( fp, " %.17g", t.lightmapVecsLuxelsPerWorldUnits[j][k] );
		fprintf( fp, " %d %d\n", t.flags, t.texdata );
	}

	const CUtlVector<DBounds> *pBounds[3] = { &g_ModelBoundsD, &g_NodeBoundsD, &g_LeafBoundsD };
	const char *pBoundsNames[3] = { "models", "nodes", "leafs" };
	for ( int b = 0; b < 3; b++ )
	{
		fprintf( fp, "%s %d\n", pBoundsNames[b], pBounds[b]->Count() );
		for ( int i = 0; i < pBounds[b]->Count(); i++ )
		{
			fprintf( fp, "%d", i );
			DumpVec( fp, (*pBounds[b])[i].mins );
			DumpVec( fp, (*pBounds[b])[i].maxs );
			fprintf( fp, "\n" );
		}
	}

	fprintf( fp, "pieces %d\n", g_CollisionPieces.Count() );
	for ( int i = 0; i < g_CollisionPieces.Count(); i++ )
	{
		const GMXCollisionPiece_t *pPiece = g_CollisionPieces[i];
		fprintf( fp, "piece %d model %d solids %d", i, pPiece->modelIndex, pPiece->solidCount );
		DumpVec( fp, pPiece->origin );
		fprintf( fp, " brushes %d\n", pPiece->brushes.Count() );
		int at = 0;
		for ( int b = 0; b < pPiece->brushes.Count(); b++ )
		{
			int count = pPiece->localPlanes[at++];
			fprintf( fp, " brush %d planes %d\n", pPiece->brushes[b], count );
			for ( int q = 0; q < count; q++ )
			{
				const int *pBits = &pPiece->localPlanes[at];
				fprintf( fp, "  %a %a %a %a\n", *(const float*)&pBits[0], *(const float*)&pBits[1], *(const float*)&pBits[2], *(const float*)&pBits[3] );
				at += 4;
			}
		}
		for ( int s = 0; s < pPiece->solids.Count() && physcollision; s++ )
		{
			Vector mins, maxs;
			physcollision->CollideGetAABB( &mins, &maxs, pPiece->solids[s], vec3_origin, vec3_angle );
			fprintf( fp, " local aabb %a %a %a %a %a %a volume %a\n", mins.x, mins.y, mins.z, maxs.x, maxs.y, maxs.z, physcollision->CollideVolume( pPiece->solids[s] ) );
		}
	}

	fprintf( fp, "staticprops %d\n", s_StaticPropOriginsD.Count() );
	for ( int i = 0; i < s_StaticPropOriginsD.Count(); i++ )
	{
		fprintf( fp, "%d", i );
		DumpVec( fp, s_StaticPropOriginsD[i] );
		fprintf( fp, "\n" );
	}

	fprintf( fp, "detailprops %d\n", s_DetailOriginsD.Count() );
	for ( int i = 0; i < s_DetailOriginsD.Count(); i++ )
	{
		fprintf( fp, "%d", i );
		DumpVec( fp, s_DetailOriginsD[i] );
		fprintf( fp, "\n" );
	}

	fprintf( fp, "cubemaps %d\n", g_nCubemapSamples );
	for ( int i = 0; i < g_nCubemapSamples; i++ )
	{
		fprintf( fp, "%d", i );
		DumpVec( fp, s_CubemapOriginsD[i] );
		fprintf( fp, "\n" );
	}

	fprintf( fp, "clipportalverts %d\n", g_nClipPortalVerts );
	for ( int i = 0; i < g_nClipPortalVerts; i++ )
	{
		fprintf( fp, "%d", i );
		DumpVec( fp, g_ClipPortalVertsD[i] );
		fprintf( fp, "\n" );
	}

	fclose( fp );
	Msg( "Wrote %s\n", g_szGMXDump );
}

//-----------------------------------------------------------------------------
// -gmx: GMX BSP revision 1 from the doubles. vbsp writes the stock file as before, then this
// reads it back through gmxbsplib, puts the doubles over what stock narrowed, and writes GMX
// in its place. Inside the stock world the integer fields (node and leaf bounds, lightmap
// extents) keep stock's values
//-----------------------------------------------------------------------------
bool g_bGMX = false;
bool g_bGMXCheck = false;

static void SetD3( double *dst, const DVector &v )
{
	dst[0] = v.x;
	dst[1] = v.y;
	dst[2] = v.z;
}

static DVector GetD3( const double *src )
{
	return DVector( src[0], src[1], src[2] );
}

static void CheckCount( const char *pWhat, size_t inFile, int inVbsp )
{
	if ( inFile != (size_t)inVbsp )
		Error( "GMX: %s: the stock file has %d, vbsp %d\n", pWhat, (int)inFile, inVbsp );
}

template <class T> static void SetBounds( T &rec, const DBounds &b )
{
	if ( IsInStockWorld( b.mins ) && IsInStockWorld( b.maxs ) )
		return;
	SetD3( rec.mins, b.mins );
	SetD3( rec.maxs, b.maxs );
}

static bool FaceInStockWorld( const dface_t &f )
{
	for ( int i = 0; i < f.numedges; i++ )
	{
		int e = dsurfedges[f.firstedge + i];
		int v = e >= 0 ? dedges[e].v[0] : dedges[-e].v[1];
		if ( !IsInStockWorld( g_DVertexes[v] ) )
			return false;
	}
	return true;
}

// stock's CalcFaceExtents on the doubles. Displacements keep the size their luxels gave
static void FaceLightmapExtents( const dface_t &f, const dtexinfo_t &tex, gmxbsp::Face &out )
{
	double mins[2] = { 1e300, 1e300 }, maxs[2] = { -1e300, -1e300 };
	for ( int i = 0; i < f.numedges; i++ )
	{
		int e = dsurfedges[f.firstedge + i];
		const DVector &p = g_DVertexes[e >= 0 ? dedges[e].v[0] : dedges[-e].v[1]];
		for ( int j = 0; j < 2; j++ )
		{
			const double *v = tex.lightmapVecsLuxelsPerWorldUnits[j];
			double val = p.x * v[0] + p.y * v[1] + p.z * v[2] + v[3];
			mins[j] = min( mins[j], val );
			maxs[j] = max( maxs[j], val );
		}
	}
	for ( int j = 0; j < 2; j++ )
	{
		out.lightmapMins[j] = (int64)floor( mins[j] );
		if ( f.dispinfo == -1 )
			out.lightmapSize[j] = (int)( ceil( maxs[j] ) - floor( mins[j] ) );
	}
}

static void PutCollision( gmxbsp::Map &map )
{
	std::vector<gmxbsp::CollideModelData> out;
	for ( int i = 0; i < nummodels; i++ )
	{
		gmxbsp::CollideModelData model;
		model.modelIndex = i;
		for ( int p = 0; p < g_CollisionPieces.Count(); p++ )
		{
			const GMXCollisionPiece_t *pPiece = g_CollisionPieces[p];
			if ( pPiece->modelIndex != i )
				continue;
			gmxbsp::CollidePieceData piece;
			SetD3( piece.origin, pPiece->origin );
			piece.solidCount = pPiece->solidCount;
			piece.data.assign( pPiece->data.Base(), pPiece->data.Base() + pPiece->data.Count() );
			piece.keydata.assign( pPiece->keydata.Base(), pPiece->keydata.Base() + pPiece->keydata.Count() );
			model.pieces.push_back( std::move( piece ) );
		}
		if ( model.pieces.empty() )
		{
			// inside the stock world: the stock collide, as one piece at the origin
			for ( const gmxbsp::CollideModelData &m : map.physCollide )
			{
				if ( m.modelIndex == i )
					model = m;
			}
		}
		if ( !model.pieces.empty() )
			out.push_back( std::move( model ) );
	}
	map.physCollide = std::move( out );
}

void WriteGMXBSP( const char *pFileName )
{
	gmxbsp::Map map;
	std::string error;
	if ( !gmxbsp::Load( pFileName, map, &error ) )
		Error( "GMX: can't read %s back: %s\n", pFileName, error.c_str() );

	// -gmxcheck: the stock file widened and narrowed again, next to it, for bspdiff
	if ( g_bGMXCheck )
	{
		char narrowed[MAX_PATH];
		V_snprintf( narrowed, sizeof( narrowed ), "%s.narrowed.bsp", pFileName );
		if ( !gmxbsp::WriteStock( narrowed, map, false, &error ) )
			Error( "GMX check: the stock file doesn't narrow back: %s\n", error.c_str() );
	}

	CheckCount( "planes", map.planes.size(), g_MainMap->nummapplanes );
	for ( int i = 0; i < g_MainMap->nummapplanes; i++ )
	{
		const plane_t &p = g_MainMap->mapplanes[i];
		SetD3( map.planes[i].normal, p.normal );
		map.planes[i].dist = p.dist;
		map.planes[i].type = p.type;
	}

	CheckCount( "vertexes", map.vertexes.size(), numvertexes );
	for ( int i = 0; i < numvertexes; i++ )
		SetD3( map.vertexes[i].point, g_DVertexes[i] );

	CheckCount( "nodes", map.nodes.size(), g_NodeBoundsD.Count() );
	for ( int i = 0; i < g_NodeBoundsD.Count(); i++ )
		SetBounds( map.nodes[i], g_NodeBoundsD[i] );
	CheckCount( "leafs", map.leafs.size(), g_LeafBoundsD.Count() );
	for ( int i = 0; i < g_LeafBoundsD.Count(); i++ )
		SetBounds( map.leafs[i], g_LeafBoundsD[i] );
	CheckCount( "models", map.models.size(), g_ModelBoundsD.Count() );
	for ( int i = 0; i < g_ModelBoundsD.Count(); i++ )
	{
		SetD3( map.models[i].mins, g_ModelBoundsD[i].mins );
		SetD3( map.models[i].maxs, g_ModelBoundsD[i].maxs );
	}

	SyncTexInfoD();
	CheckCount( "texinfo", map.texinfo.size(), g_TexInfoD.Count() );
	for ( int i = 0; i < g_TexInfoD.Count(); i++ )
	{
		const dtexinfo_t &t = g_TexInfoD[i];
		memcpy( map.texinfo[i].textureVecs, t.textureVecsTexelsPerWorldUnits, sizeof( map.texinfo[i].textureVecs ) );
		memcpy( map.texinfo[i].lightmapVecs, t.lightmapVecsLuxelsPerWorldUnits, sizeof( map.texinfo[i].lightmapVecs ) );
	}

	// on a map past the stock world every face's extents come from the doubles: a brush entity's
	// faces sit near its origin, but stock's float texinfo holds that far origin in its shifts
	bool bFarMap = !IsInStockWorld( g_ModelBoundsD[0].mins ) || !IsInStockWorld( g_ModelBoundsD[0].maxs );
	CheckCount( "faces", map.faces.size(), numfaces );
	for ( int i = 0; i < numfaces; i++ )
	{
		gmxbsp::Face &f = map.faces[i];
		f.area = g_FaceAreaD[i];
		bool bLit = !( texinfo[dfaces[i].texinfo].flags & ( SURF_SKY | SURF_NOLIGHT ) );
		if ( bLit && ( bFarMap || !FaceInStockWorld( dfaces[i] ) ) )
			FaceLightmapExtents( dfaces[i], g_TexInfoD[dfaces[i].texinfo], f );
		// no lightmaps before vrad: stock leaves lightofs 0 there, GMX says none
		f.lightofs = -1;
		f.lightingLayers = 0;
	}

	for ( gmxbsp::Occluder &o : map.occlusion.occluders )
	{
		DVector mins( DBL_MAX, DBL_MAX, DBL_MAX ), maxs( -DBL_MAX, -DBL_MAX, -DBL_MAX );
		for ( int p = o.firstPoly; p < o.firstPoly + o.polyCount; p++ )
		{
			const gmxbsp::OccluderPoly &poly = map.occlusion.polys[p];
			for ( int k = 0; k < poly.vertexCount; k++ )
			{
				const DVector &v = g_DVertexes[map.occlusion.vertexIndices[poly.firstVertexIndex + k]];
				mins = mins.Min( v );
				maxs = maxs.Max( v );
			}
		}
		if ( mins.x <= maxs.x )
		{
			SetD3( o.mins, mins );
			SetD3( o.maxs, maxs );
		}
	}

	CheckCount( "clip portal verts", map.clipPortalVerts.size(), g_nClipPortalVerts );
	for ( int i = 0; i < g_nClipPortalVerts; i++ )
		SetD3( map.clipPortalVerts[i].point, g_ClipPortalVertsD[i] );

	CheckCount( "dispinfo", map.dispInfo.size(), nummapdispinfo );
	for ( int i = 0; i < nummapdispinfo; i++ )
		SetD3( map.dispInfo[i].startPosition, mapdispinfo[i].startPositionD );

	CheckCount( "leaf water data", map.leafWaterData.size(), numleafwaterdata );
	for ( int i = 0; i < numleafwaterdata; i++ )
	{
		map.leafWaterData[i].surfaceZ = g_LeafWaterDataD[i][0];
		map.leafWaterData[i].minZ = g_LeafWaterDataD[i][1];
	}

	CheckCount( "prim verts", map.primVerts.size(), g_numprimverts );
	for ( int i = 0; i < g_numprimverts; i++ )
		SetD3( map.primVerts[i].point, g_PrimVertsD[i] );

	CheckCount( "cubemaps", map.cubemaps.size(), g_nCubemapSamples );
	for ( int i = 0; i < g_nCubemapSamples; i++ )
		SetD3( map.cubemaps[i].origin, s_CubemapOriginsD[i] );

	CheckCount( "overlays", map.overlays.size(), g_nOverlayCount );
	for ( int i = 0; i < g_nOverlayCount; i++ )
		SetD3( map.overlays[i].origin, g_OverlayOriginsD[i] );
	CheckCount( "water overlays", map.waterOverlays.size(), g_nWaterOverlayCount );
	for ( int i = 0; i < g_nWaterOverlayCount; i++ )
		SetD3( map.waterOverlays[i].origin, g_WaterOverlayOriginsD[i] );

	CheckCount( "static props", map.staticProps.props.size(), s_StaticPropOriginsD.Count() );
	for ( int i = 0; i < s_StaticPropOriginsD.Count(); i++ )
	{
		SetD3( map.staticProps.props[i].origin, s_StaticPropOriginsD[i] );
		SetD3( map.staticProps.props[i].lightingOrigin, s_StaticPropLightingOriginsD[i] );
	}
	CheckCount( "detail props", map.detailProps.props.size(), s_DetailOriginsD.Count() );
	for ( int i = 0; i < s_DetailOriginsD.Count(); i++ )
		SetD3( map.detailProps.props[i].origin, s_DetailOriginsD[i] );

	PutCollision( map );

	// PhysDisp holds the displacements' hulls in absolute floats. It's optional: past the stock
	// world it goes, and the engine builds displacement collision itself
	if ( !IsInStockWorld( g_ModelBoundsD[0].mins ) || !IsInStockWorld( g_ModelBoundsD[0].maxs ) )
	{
		map.stock[LUMP_PHYSDISP].data.clear();
	}

	// the box GMX treats as the map
	SetD3( map.coreMins, g_ModelBoundsD[0].mins );
	SetD3( map.coreMaxs, g_ModelBoundsD[0].maxs );

	Msg( "Writing %s as GMX\n", pFileName );
	if ( !gmxbsp::Write( pFileName, map, &error ) )
		Error( "GMX: %s\n", error.c_str() );

	if ( g_bGMXCheck )
	{
		gmxbsp::Map back;
		if ( !gmxbsp::Load( pFileName, back, &error ) )
			Error( "GMX check: %s doesn't read back: %s\n", pFileName, error.c_str() );
		std::string diff = gmxbsp::Compare( map, back );
		if ( !diff.empty() )
			Error( "GMX check: %s reads back different: %s\n", pFileName, diff.c_str() );

		// and the doubles vbsp holds, through the reader
		int bad = 0;
		for ( int i = 0; i < numvertexes; i++ )
			bad += !( GetD3( back.vertexes[i].point ) == g_DVertexes[i] );
		for ( int i = 0; i < g_MainMap->nummapplanes; i++ )
			bad += !( GetD3( back.planes[i].normal ) == g_MainMap->mapplanes[i].normal && back.planes[i].dist == g_MainMap->mapplanes[i].dist );
		for ( int i = 0; i < g_TexInfoD.Count(); i++ )
			bad += memcmp( back.texinfo[i].textureVecs, g_TexInfoD[i].textureVecsTexelsPerWorldUnits, sizeof( back.texinfo[i].textureVecs ) ) != 0 ||
				memcmp( back.texinfo[i].lightmapVecs, g_TexInfoD[i].lightmapVecsLuxelsPerWorldUnits, sizeof( back.texinfo[i].lightmapVecs ) ) != 0;
		for ( int i = 0; i < g_ModelBoundsD.Count(); i++ )
			bad += !( GetD3( back.models[i].mins ) == g_ModelBoundsD[i].mins && GetD3( back.models[i].maxs ) == g_ModelBoundsD[i].maxs );
		for ( int i = 0; i < s_StaticPropOriginsD.Count(); i++ )
			bad += !( GetD3( back.staticProps.props[i].origin ) == s_StaticPropOriginsD[i] );
		for ( int i = 0; i < s_DetailOriginsD.Count(); i++ )
			bad += !( GetD3( back.detailProps.props[i].origin ) == s_DetailOriginsD[i] );
		for ( int i = 0; i < g_nCubemapSamples; i++ )
			bad += !( GetD3( back.cubemaps[i].origin ) == s_CubemapOriginsD[i] );
		for ( int i = 0; i < g_nClipPortalVerts; i++ )
			bad += !( GetD3( back.clipPortalVerts[i].point ) == g_ClipPortalVertsD[i] );
		for ( int i = 0; i < numfaces; i++ )
			bad += back.faces[i].area != g_FaceAreaD[i];
		if ( bad )
			Error( "GMX check: %d records read back different from vbsp's doubles\n", bad );
		Msg( "GMX check: %s reads back as written: %d planes, %d vertexes, %d texinfo, %d faces, %d models, %d collision pieces\n",
			pFileName, g_MainMap->nummapplanes, numvertexes, g_TexInfoD.Count(), numfaces, nummodels, g_CollisionPieces.Count() );
	}
}
