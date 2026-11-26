#include "gmod_float.h"
#include <cmath>
#include <cfloat>

// precise, or /fp:fast reorders the sums and the rounding no longer matches GMod's
#pragma float_control( precise, on, push )

void GModWindingCenter( winding_t *w, Vector &center, const DVector &frame )
{
	center.Init();
	for ( int i = 0; i < w->numpoints; i++ )
	{
		Vector p = ToLocal( w->p[i], frame );
		center.x = p.x + center.x;
		center.y = center.y + p.y;
		center.z = center.z + p.z;
	}
	float scale = (float)( 1.0 / (double)w->numpoints );
	center.x *= scale;
	center.y *= scale;
	center.z *= scale;
}

static float TriangleCross( const Vector &p0, const Vector &pa, const Vector &pb )
{
	Vector d1 = pa - p0;
	Vector d2 = pb - p0;
	float cx = d1.y * d2.z - d1.z * d2.y;
	float cy = d1.z * d2.x - d1.x * d2.z;
	float cz = d1.x * d2.y - d1.y * d2.x;
	return sqrtf( cy * cy + cx * cx + cz * cz );
}

float GModWindingArea( winding_t *w, const DVector &frame )
{
	float total = 0.0f;
	Vector p0 = ToLocal( w->p[0], frame );
	for ( int i = 2; i < w->numpoints; i++ )
		total += TriangleCross( p0, ToLocal( w->p[i-1], frame ), ToLocal( w->p[i], frame ) );
	return total * 0.5f;
}

float GModWindingAreaAndBalancePoint( winding_t *w, Vector &center, const DVector &frame )
{
	center.Init();
	if ( !w )
		return 0.0f;

	float total = 0.0f;
	Vector p0 = ToLocal( w->p[0], frame );
	for ( int i = 2; i < w->numpoints; i++ )
	{
		Vector pa = ToLocal( w->p[i-1], frame );
		Vector pb = ToLocal( w->p[i], frame );
		float area = TriangleCross( p0, pa, pb );
		total += area;

		float third = area * ( 1.0f / 3.0f );
		center.x = third * pa.x + center.x;
		center.y = third * pa.y + center.y;
		center.z = third * pa.z + center.z;
		center.x = third * pb.x + center.x;
		center.y = third * pb.y + center.y;
		center.z = third * pb.z + center.z;
		center.x = third * p0.x + center.x;
		center.y = third * p0.y + center.y;
		center.z = third * p0.z + center.z;
	}
	if ( total != 0.0f )
	{
		float inv = 1.0f / total;
		center.x *= inv;
		center.y *= inv;
		center.z *= inv;
	}
	return total * 0.5f;
}

void GModClipWindingEpsilon( winding_t *in, const Vector &normal, float dist, float epsilon, winding_t **front, winding_t **back, const DVector &frame )
{
	float dists[MAX_POINTS_ON_WINDING+4];
	int sides[MAX_POINTS_ON_WINDING+4];
	int counts[3] = { 0, 0, 0 };

	for ( int i = 0; i < in->numpoints; i++ )
	{
		Vector p = ToLocal( in->p[i], frame );
		float dot = ( p.x * normal.x + p.y * normal.y + p.z * normal.z ) - dist;
		dists[i] = dot;
		if ( dot > epsilon )
			sides[i] = SIDE_FRONT;
		else if ( dot < -epsilon )
			sides[i] = SIDE_BACK;
		else
			sides[i] = SIDE_ON;
		counts[sides[i]]++;
	}
	sides[in->numpoints] = sides[0];
	dists[in->numpoints] = dists[0];

	*front = *back = NULL;
	if ( !counts[0] )
	{
		*back = CopyWinding( in );
		return;
	}
	if ( !counts[1] )
	{
		*front = CopyWinding( in );
		return;
	}

	int maxpts = in->numpoints + 4;
	winding_t *f = *front = AllocWinding( maxpts );
	winding_t *b = *back = AllocWinding( maxpts );

	for ( int i = 0; i < in->numpoints; i++ )
	{
		Vector p1 = ToLocal( in->p[i], frame );
		if ( sides[i] == SIDE_ON )
		{
			f->p[f->numpoints++] = ToWorld( p1, frame );
			b->p[b->numpoints++] = ToWorld( p1, frame );
			continue;
		}
		if ( sides[i] == SIDE_FRONT )
			f->p[f->numpoints++] = ToWorld( p1, frame );
		if ( sides[i] == SIDE_BACK )
			b->p[b->numpoints++] = ToWorld( p1, frame );

		if ( sides[i+1] == SIDE_ON || sides[i+1] == sides[i] )
			continue;

		Vector p2 = ToLocal( in->p[( i + 1 ) % in->numpoints], frame );
		Vector mid;
		for ( int j = 0; j < 3; j++ )
		{
			if ( normal[j] == 1.0f )
				mid[j] = dist;
			else if ( normal[j] == -1.0f )
				mid[j] = -dist;
			else
				mid[j] = p1[j] + ( dists[i] / ( dists[i] - dists[i+1] ) ) * ( p2[j] - p1[j] );
		}
		f->p[f->numpoints++] = ToWorld( mid, frame );
		b->p[b->numpoints++] = ToWorld( mid, frame );
	}

	if ( f->numpoints > maxpts || b->numpoints > maxpts )
		Error( "ClipWinding: points exceeded estimate" );
	if ( f->numpoints > MAX_POINTS_ON_WINDING || b->numpoints > MAX_POINTS_ON_WINDING )
		Error( "ClipWinding: MAX_POINTS_ON_WINDING" );
}

float GModVectorNormalize( Vector &v )
{
	float radius = sqrtf( v.x * v.x + v.y * v.y + v.z * v.z );
	float inv = 1.0f / ( radius + FLT_EPSILON );
	v.x *= inv;
	v.y *= inv;
	v.z *= inv;
	return radius;
}

winding_t *GModBaseWindingForPlane( const Vector &normal, float dist, const DVector &frame )
{
	int x = -1;
	float max = -1.0f;
	for ( int i = 0; i < 3; i++ )
	{
		float v = fabsf( normal[i] );
		if ( v > max )
		{
			x = i;
			max = v;
		}
	}
	if ( x == -1 )
		Error( "BaseWindingForPlane: no axis found" );

	Vector vup( 0.0f, 0.0f, 0.0f );
	if ( x == 2 )
		vup.x = 1.0f;
	else
		vup.z = 1.0f;

	float v = -( normal.x * vup.x + normal.y * vup.y + normal.z * vup.z );
	vup.x = vup.x + normal.x * v;
	vup.y = vup.y + normal.y * v;
	vup.z = vup.z + normal.z * v;
	VectorNormalize( vup );

	Vector vright;
	vright.x = ( normal.z * vup.y - normal.y * vup.z ) * 65536.0f;
	vright.y = ( normal.x * vup.z - normal.z * vup.x ) * 65536.0f;
	vright.z = ( normal.y * vup.x - normal.x * vup.y ) * 65536.0f;
	vup *= 65536.0f;

	Vector org = normal * dist;
	winding_t *w = AllocWinding( 4 );
	w->p[0] = ToWorld( ( org - vright ) + vup, frame );
	w->p[1] = ToWorld( ( org + vright ) + vup, frame );
	w->p[2] = ToWorld( ( org + vright ) - vup, frame );
	w->p[3] = ToWorld( ( org - vright ) - vup, frame );
	w->numpoints = 4;
	return w;
}

void GModChopWindingInPlace( winding_t **inout, const Vector &normal, float dist, float epsilon, const DVector &frame )
{
	winding_t *front, *back;
	GModClipWindingEpsilon( *inout, normal, dist, epsilon, &front, &back, frame );
	if ( back )
		FreeWinding( back );
	FreeWinding( *inout );
	*inout = front;
}

#pragma float_control( pop )
