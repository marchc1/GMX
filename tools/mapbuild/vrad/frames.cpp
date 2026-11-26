#include "vrad.h"
#include "frames.h"

DVector g_vWorldOffset( 0.0, 0.0, 0.0 );
bool g_bWorldOffset = false;

static CUtlVector<DVector> s_FaceFrames;

DVector WorldVertex( int v )
{
	return AddFrame( ToDVector( dvertexes[v].point ), g_vWorldOffset );
}

double WorldPlaneDist( int planenum )
{
	const dplane_t &p = dplanes[planenum];
	return (double)p.dist + DotProduct( ToDVector( p.normal ), g_vWorldOffset );
}

double WorldTexShift( const float vecs[4] )
{
	return (double)vecs[3] - ( vecs[0] * g_vWorldOffset.x + vecs[1] * g_vWorldOffset.y + vecs[2] * g_vWorldOffset.z );
}

// the BSP to frame shift first: it's exact, and then a far copy of a map gives the same numbers as a near one
Vector LocalVertex( int v, const DVector &frame )
{
	return ToVector( AddFrame( ToDVector( dvertexes[v].point ), g_vWorldOffset - frame ) );
}

float LocalPlaneDist( int planenum, const DVector &frame )
{
	const dplane_t &p = dplanes[planenum];
	DVector shift = g_vWorldOffset - frame;
	if ( shift.x == 0.0 && shift.y == 0.0 && shift.z == 0.0 )
		return p.dist;
	return (float)( (double)p.dist + DotProduct( ToDVector( p.normal ), shift ) );
}

float LocalTexShift( const float vecs[4], const DVector &frame )
{
	DVector shift = frame - g_vWorldOffset;
	if ( shift.x == 0.0 && shift.y == 0.0 && shift.z == 0.0 )
		return vecs[3];
	return (float)( (double)vecs[3] + ( vecs[0] * shift.x + vecs[1] * shift.y + vecs[2] * shift.z ) );
}

void LocalWindingBounds( winding_t *w, const DVector &frame, Vector &mins, Vector &maxs )
{
	DVector dmins, dmaxs;
	ClearBounds( dmins, dmaxs );
	for ( int i = 0; i < w->numpoints; i++ )
		AddPointToBounds( w->p[i] - frame, dmins, dmaxs );
	mins = ToVector( dmins );
	maxs = ToVector( dmaxs );
}

float LocalPlaneDist( const dplane_t *plane, const DVector &frame )
{
	int index = plane - dplanes;
	if ( index >= 0 && index < numplanes )
		return LocalPlaneDist( index, frame );
	DVector n = ToDVector( plane->normal );
	return (float)( (double)plane->dist + DotProduct( n, g_vWorldOffset - frame ) );
}

float PatchPlaneDist( const CPatch *p )
{
	if ( g_pFaces[p->faceNumber].dispinfo != -1 )
		return p->plane->dist;
	return LocalPlaneDist( p->plane, PatchFrame( p ) );
}

void ComputeFaceFrames()
{
	s_FaceFrames.SetCount( numfaces );
	for ( int i = 0; i < numfaces; i++ )
	{
		dface_t *f = &dfaces[i];
		DVector sum( 0.0, 0.0, 0.0 );
		for ( int j = 0; j < f->numedges; j++ )
		{
			int se = dsurfedges[f->firstedge + j];
			int v = se < 0 ? dedges[-se].v[1] : dedges[se].v[0];
			sum += WorldVertex( v );
		}
		s_FaceFrames[i] = FrameOrigin( f->numedges ? sum / f->numedges : sum );
	}
}

const DVector &FaceFrame( int facenum )
{
	return s_FaceFrames[facenum];
}

DVector EntityWorldOrigin( entity_t *e, const char *key )
{
	DVector d;
	GetDVectorForKey( e, (char *)key, d );
	if ( fabs( d.x ) < 16777216.0 && fabs( d.y ) < 16777216.0 && fabs( d.z ) < 16777216.0 )
	{
		Vector f;
		GetVectorForKey( e, (char *)key, f );
		d = ToDVector( f );
	}
	return AddFrame( d, g_vWorldOffset );
}

int PointLeafnumWorld( const DVector &p )
{
	DVector frame = FrameOrigin( p );
	return PointLeafnum( frame, ToLocal( p, frame ) );
}

int ClusterFromWorldPoint( const DVector &p )
{
	DVector frame = FrameOrigin( p );
	return ClusterFromPoint( frame, ToLocal( p, frame ) );
}

CUtlVector<DVector> g_WorldLightOrigins;

DVector WorldLightOrigin( int i )
{
	if ( g_WorldLightOrigins.Count() == *pNumworldlights )
		return g_WorldLightOrigins[i];
	return AddFrame( ToDVector( dworldlights[i].origin ), g_vWorldOffset );
}

DVector LeafFrame( int leafnum )
{
	DVector mins, maxs;
	WorldLeafBounds( leafnum, mins, maxs );
	return FrameOrigin( ( mins + maxs ) * 0.5 );
}

void LocalLeafBounds( int leafnum, const DVector &frame, Vector &mins, Vector &maxs )
{
	DVector wmins, wmaxs;
	WorldLeafBounds( leafnum, wmins, wmaxs );
	mins = ToLocal( wmins, frame );
	maxs = ToLocal( wmaxs, frame );
}

void WorldLeafBounds( int leafnum, DVector &mins, DVector &maxs )
{
	for ( int i = 0; i < 3; i++ )
	{
		mins[i] = (double)dleafs[leafnum].mins[i] + g_vWorldOffset[i];
		maxs[i] = (double)dleafs[leafnum].maxs[i] + g_vWorldOffset[i];
	}
}
