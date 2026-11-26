// GMX helpers for vbsp: local origins for far geometry, double matrices

#include "vbsp.h"
#include "vphysics_interface.h"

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
		fprintf( fp, "piece %d model %d contents %d", i, pPiece->modelIndex, pPiece->contentsMask );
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
		if ( pPiece->pCollide && physcollision )
		{
			Vector mins, maxs;
			physcollision->CollideGetAABB( &mins, &maxs, pPiece->pCollide, vec3_origin, vec3_angle );
			fprintf( fp, " local aabb %a %a %a %a %a %a volume %a\n", mins.x, mins.y, mins.z, maxs.x, maxs.y, maxs.z, physcollision->CollideVolume( pPiece->pCollide ) );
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
