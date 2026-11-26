// Positions are double. Lighting and ray tracing run in float, relative to the origin of the cell they're in.
// Cells are FRAME_SIZE on a side and centered on multiples of it, so a stock map (inside +-16384) is all in
// cell 0, where local and world coordinates are the same numbers.
#pragma once

#include "dvector.h"
#include "bspfile.h"
#include "utlvector.h"

const double FRAME_SIZE = 65536.0;

// the -gmx_offset test harness moves the whole BSP by this, in double, as it's loaded
extern DVector g_vWorldOffset;
extern bool g_bWorldOffset;

inline double FrameCoord( double x )
{
	return floor( x / FRAME_SIZE + 0.5 ) * FRAME_SIZE;
}

inline DVector FrameOrigin( const DVector &p )
{
	return DVector( FrameCoord( p.x ), FrameCoord( p.y ), FrameCoord( p.z ) );
}

inline Vector ToLocal( const DVector &p, const DVector &frame )
{
	return ToVector( p - frame );
}

// adds an offset, keeping -0 when the offset is zero, so cell 0 gives back the same bits
inline DVector AddFrame( const DVector &p, const DVector &frame )
{
	if ( frame.x == 0.0 && frame.y == 0.0 && frame.z == 0.0 )
		return p;
	return p + frame;
}

inline DVector ToWorld( const Vector &p, const DVector &frame )
{
	return AddFrame( ToDVector( p ), frame );
}

// moves a frame-local point into another frame. The offset is a multiple of FRAME_SIZE, so it's exact
inline Vector Reframe( const Vector &p, const DVector &from, const DVector &to )
{
	if ( from == to )
		return p;
	return ToVector( ToDVector( p ) + ( from - to ) );
}

// BSP positions in world space, with the offset applied
DVector WorldVertex( int v );
double WorldPlaneDist( int planenum );
// lightmapVecs[i][3] (or textureVecs) for world space
double WorldTexShift( const float vecs[4] );

// the same, in a frame
Vector LocalVertex( int v, const DVector &frame );
float LocalPlaneDist( int planenum, const DVector &frame );
float LocalTexShift( const float vecs[4], const DVector &frame );

// bounds of a world space winding, in a frame
void LocalWindingBounds( struct winding_t *w, const DVector &frame, Vector &mins, Vector &maxs );
// a plane's dist in a frame. Also takes the extra planes vrad makes for origined brush models
float LocalPlaneDist( const dplane_t *plane, const DVector &frame );

// where a face is lit from: the cell of its vertex average
const DVector &FaceFrame( int facenum );
void ComputeFaceFrames();

// an entity's origin key in world space. Inside the float range it's read as float, as stock does
DVector EntityWorldOrigin( struct entity_t *e, const char *key = "origin" );

// leaf ambient, detail props and static prop lighting still work in BSP coordinates (float). This gives
// the frame and frame coordinates of such a point
inline void BspToFrame( const Vector &bsp, DVector &frame, Vector &local )
{
	DVector world = AddFrame( ToDVector( bsp ), g_vWorldOffset );
	frame = FrameOrigin( world );
	local = ToLocal( world, frame );
}

// the leaf and cluster at a world point, tested in its own frame
int PointLeafnumWorld( const DVector &p );
int ClusterFromWorldPoint( const DVector &p );

// world space bounds of a leaf, from the short bounds in the BSP
void WorldLeafBounds( int leafnum, DVector &mins, DVector &maxs );
// the cell of a leaf's center, and its bounds there
DVector LeafFrame( int leafnum );
void LocalLeafBounds( int leafnum, const DVector &frame, Vector &mins, Vector &maxs );

// dworldlights[i]'s origin in world space
DVector WorldLightOrigin( int i );
extern CUtlVector<DVector> g_WorldLightOrigins;
