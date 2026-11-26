//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose:
//
// $Workfile:     $
// $Date:         $
//
//-----------------------------------------------------------------------------
// $Log: $
//
// $NoKeywords: $
//=============================================================================//

#ifndef POLYLIB_H
#define POLYLIB_H
#pragma once

#ifndef MATHLIB_H
#include "mathlib/mathlib.h"
#endif

#include "dvector.h"

// GMX: windings are double precision
struct winding_t
{
	int		numpoints;
	DVector	*p;		// variable sized
	int		maxpoints;
	winding_t *next;
};

#define	MAX_POINTS_ON_WINDING	64

// you can define on_epsilon in the makefile as tighter
// point on plane side epsilon
// todo: need a world-space epsilon, a lightmap-space epsilon, and a texture space epsilon
// or at least convert from a world-space epsilon to lightmap and texture space epsilons
#ifndef	ON_EPSILON
#define	ON_EPSILON	0.1
#endif


winding_t	*AllocWinding (int points);
double	WindingArea (winding_t *w);
void	WindingCenter (winding_t *w, DVector &center);
double	WindingAreaAndBalancePoint( winding_t *w, DVector &center );
void	ClipWindingEpsilon (winding_t *in, const DVector &normal, double dist,
				double epsilon, winding_t **front, winding_t **back);

// translates everything by offset, then does the clip, then translates back (to keep precision)
void ClipWindingEpsilon_Offset( winding_t *in, const DVector &normal, double dist, double epsilon, winding_t **front, winding_t **back, const DVector &offset );

void	ClassifyWindingEpsilon( winding_t *in, const DVector &normal, double dist,
				double epsilon, winding_t **front, winding_t **back, winding_t **on);
void	ClassifyWindingEpsilon_Offset( winding_t *in, const DVector &normal, double dist,
				double epsilon, winding_t **front, winding_t **back, winding_t **on, const DVector &offset);

winding_t	*ChopWinding (winding_t *in, const DVector &normal, double dist);
winding_t	*CopyWinding (winding_t *w);
winding_t	*ReverseWinding (winding_t *w);
winding_t	*BaseWindingForPlane (const DVector &normal, double dist);
void	CheckWinding (winding_t *w);
void	WindingPlane (winding_t *w, DVector &normal, double *dist);
void	RemoveColinearPoints (winding_t *w);
int		WindingOnPlaneSide (winding_t *w, const DVector &normal, double dist);
void	FreeWinding (winding_t *w);
void	WindingBounds (winding_t *w, DVector &mins, DVector &maxs);

void	ChopWindingInPlace (winding_t **w, const DVector &normal, double dist, double epsilon);
// frees the original if clipped

bool PointInWinding( DVector const &pt, winding_t *pWinding );

// translates a winding by offset
void TranslateWinding( winding_t *pWinding, const DVector &offset );

void pw(winding_t *w);


// GMX float bridge. Lets the stock float tool code call the double windings: planes and points go in
// widened, results come out narrowed. Delete this block once a tool is converted and fix what breaks.
#ifndef POLYLIB_NO_FLOAT_BRIDGE

inline void WindingCenter( winding_t *w, Vector &center )
{
	DVector d;
	WindingCenter( w, d );
	center = ToVector( d );
}

inline vec_t WindingAreaAndBalancePoint( winding_t *w, Vector &center )
{
	DVector d;
	double area = WindingAreaAndBalancePoint( w, d );
	center = ToVector( d );
	return (vec_t)area;
}

inline void ClipWindingEpsilon( winding_t *in, const Vector &normal, vec_t dist, vec_t epsilon, winding_t **front, winding_t **back )
{
	ClipWindingEpsilon( in, ToDVector( normal ), dist, epsilon, front, back );
}

inline void ClipWindingEpsilon_Offset( winding_t *in, const Vector &normal, vec_t dist, vec_t epsilon, winding_t **front, winding_t **back, const Vector &offset )
{
	ClipWindingEpsilon_Offset( in, ToDVector( normal ), dist, epsilon, front, back, ToDVector( offset ) );
}

inline void ClassifyWindingEpsilon( winding_t *in, const Vector &normal, vec_t dist, vec_t epsilon, winding_t **front, winding_t **back, winding_t **on )
{
	ClassifyWindingEpsilon( in, ToDVector( normal ), dist, epsilon, front, back, on );
}

inline void ClassifyWindingEpsilon_Offset( winding_t *in, const Vector &normal, vec_t dist, vec_t epsilon, winding_t **front, winding_t **back, winding_t **on, const Vector &offset )
{
	ClassifyWindingEpsilon_Offset( in, ToDVector( normal ), dist, epsilon, front, back, on, ToDVector( offset ) );
}

inline winding_t *ChopWinding( winding_t *in, const Vector &normal, vec_t dist )
{
	return ChopWinding( in, ToDVector( normal ), dist );
}

inline winding_t *BaseWindingForPlane( const Vector &normal, vec_t dist )
{
	return BaseWindingForPlane( ToDVector( normal ), dist );
}

inline void WindingPlane( winding_t *w, Vector &normal, vec_t *dist )
{
	DVector d;
	double dd;
	WindingPlane( w, d, &dd );
	normal = ToVector( d );
	*dist = (vec_t)dd;
}

inline int WindingOnPlaneSide( winding_t *w, const Vector &normal, vec_t dist )
{
	return WindingOnPlaneSide( w, ToDVector( normal ), dist );
}

inline void WindingBounds( winding_t *w, Vector &mins, Vector &maxs )
{
	DVector dmins, dmaxs;
	WindingBounds( w, dmins, dmaxs );
	mins = ToVector( dmins );
	maxs = ToVector( dmaxs );
}

inline void ChopWindingInPlace( winding_t **w, const Vector &normal, vec_t dist, vec_t epsilon )
{
	ChopWindingInPlace( w, ToDVector( normal ), dist, epsilon );
}

inline bool PointInWinding( Vector const &pt, winding_t *pWinding )
{
	return PointInWinding( ToDVector( pt ), pWinding );
}

inline void TranslateWinding( winding_t *pWinding, const Vector &offset )
{
	TranslateWinding( pWinding, ToDVector( offset ) );
}

#endif // POLYLIB_NO_FLOAT_BRIDGE

#endif // POLYLIB_H
