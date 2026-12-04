//========= Copyright Valve Corporation, All rights reserved. ============//
//
// Purpose:
//
// $NoKeywords: $
//
//=============================================================================//
#include "vis.h"
#include "threads.h"
#include <intrin.h>
#include <vector>
#include <atomic>

int g_TraceClusterStart = -1;
int g_TraceClusterStop = -1;
/*

  each portal will have a list of all possible to see from first portal

  if (!thread->portalmightsee[portalnum])

  portal mightsee

  for p2 = all other portals in leaf
	get sperating planes
	for all portals that might be seen by p2
		mark as unseen if not present in seperating plane
	flood fill a new mightsee
	save as passagemightsee


  void CalcMightSee (leaf_t *leaf,
*/

int CountBits (byte *bits, int numbits)
{
	int		i;
	int		c;

	c = 0;
	for (i=0 ; i<numbits ; i++)
		if ( CheckBit( bits, i ) )
			c++;

	return c;
}

int CountBits64 (const uint64 *bits, int numqwords)
{
	int c = 0;
	for (int i = 0; i < numqwords; i++)
		c += (int)__popcnt64( bits[i] );
	return c;
}

int		c_fullskip;
int		c_portalskip, c_leafskip;
int		c_vistest, c_mighttest;

int		c_chop, c_nochop;

int		active;

// clusters a line can't leave and enter again
static bool	*s_ClusterConvex;

//-----------------------------------------------------------------------------
// Per thread scratch, kept between work items
//-----------------------------------------------------------------------------
struct visthread_t
{
	std::vector<uint64 *>	might;		// [clusters] one per recursion depth
	uint64					*chain;		// [clusters] convex clusters on the current chain
	uint64					*frontknown;	// [portals]
	uint64					*front;		// [portals] PortalCanSee from the base portal
	uint64					*candidates;	// [portals] refine
	std::vector<int>		flood;
};

static visthread_t	*s_Threads[MAX_TOOL_THREADS+1];

static int PortalQwords()
{
	return portalbytes / 8;
}

static uint64 *NewBits( int qwords )
{
	uint64 *bits = (uint64 *)malloc( qwords * sizeof( uint64 ) );
	memset( bits, 0, qwords * sizeof( uint64 ) );
	return bits;
}

static visthread_t *GetVisThread( int iThread )
{
	visthread_t *t = s_Threads[iThread];
	if ( !t )
	{
		t = new visthread_t;
		t->chain = NewBits( leafqwords );
		t->frontknown = NewBits( PortalQwords() );
		t->front = NewBits( PortalQwords() );
		t->candidates = NewBits( PortalQwords() );
		s_Threads[iThread] = t;
	}
	return t;
}

static uint64 *MightAtDepth( visthread_t *t, int depth )
{
	while ( (int)t->might.size() <= depth )
		t->might.push_back( NewBits( leafqwords ) );
	return t->might[depth];
}

static inline bool TestBit64( const uint64 *bits, int i )
{
	return ( bits[i >> 6] >> ( i & 63 ) ) & 1;
}

static inline void SetBit64( uint64 *bits, int i )
{
	bits[i >> 6] |= 1ull << ( i & 63 );
}

static inline void ClearBit64( uint64 *bits, int i )
{
	bits[i >> 6] &= ~( 1ull << ( i & 63 ) );
}


void CheckStack (leaf_t *leaf, threaddata_t *thread)
{
	pstack_t	*p, *p2;

	for (p=thread->pstack_head.next ; p ; p=p->next)
	{
//		Msg ("=");
		if (p->leaf == leaf)
			Error ("CheckStack: leaf recursion");
		for (p2=thread->pstack_head.next ; p2 != p ; p2=p2->next)
			if (p2->leaf == p->leaf)
				Error ("CheckStack: late leaf recursion");
	}
//	Msg ("\n");
}


winding_t *AllocStackWinding (pstack_t *stack)
{
	int		i;

	for (i=0 ; i<3 ; i++)
	{
		if (stack->freewindings[i])
		{
			stack->freewindings[i] = 0;
			return &stack->windings[i];
		}
	}

	Error ("Out of memory. AllocStackWinding: failed");

	return NULL;
}

void FreeStackWinding (winding_t *w, pstack_t *stack)
{
	int		i;

	i = w - stack->windings;

	if (i<0 || i>2)
		return;		// not from local

	if (stack->freewindings[i])
		Error ("FreeStackWinding: allready free");
	stack->freewindings[i] = 1;
}

/*
==============
ChopWinding

==============
*/

#ifdef _WIN32
#pragma warning (disable:4701)
#endif

winding_t	*ChopWinding (winding_t *in, pstack_t *stack, plane_t *split)
{
	double	dists[128];
	int		sides[128];
	int		counts[3];
	double	dot;
	int		i, j;
	DVector	mid;
	winding_t	*neww;

	// bounding sphere first, the radius has half an epsilon of slack
	dot = DotProduct (in->center, split->normal) - split->dist;
	if (dot - in->radius > -ON_VIS_EPSILON)
		return in;
	if (dot + in->radius < -ON_VIS_EPSILON)
	{
		FreeStackWinding (in, stack);
		return NULL;
	}

	counts[0] = counts[1] = counts[2] = 0;

// determine sides for each point
	for (i=0 ; i<in->numpoints ; i++)
	{
		dot = DotProduct (in->points[i], split->normal);
		dot -= split->dist;
		dists[i] = dot;
		if (dot > ON_VIS_EPSILON)
			sides[i] = SIDE_FRONT;
		else if (dot < -ON_VIS_EPSILON)
			sides[i] = SIDE_BACK;
		else
		{
			sides[i] = SIDE_ON;
		}
		counts[sides[i]]++;
	}

	if (!counts[1])
		return in;		// completely on front side

	if (!counts[0])
	{
		FreeStackWinding (in, stack);
		return NULL;
	}

	sides[i] = sides[0];
	dists[i] = dists[0];

	neww = AllocStackWinding (stack);

	neww->numpoints = 0;
	neww->center = in->center;
	neww->radius = in->radius;

	for (i=0 ; i<in->numpoints ; i++)
	{
		DVector& p1 = in->points[i];

		if (neww->numpoints == MAX_POINTS_ON_FIXED_WINDING)
		{
			FreeStackWinding (neww, stack);
			return in;		// can't chop -- fall back to original
		}

		if (sides[i] == SIDE_ON)
		{
			VectorCopy (p1, neww->points[neww->numpoints]);
			neww->numpoints++;
			continue;
		}

		if (sides[i] == SIDE_FRONT)
		{
			VectorCopy (p1, neww->points[neww->numpoints]);
			neww->numpoints++;
		}

		if (sides[i+1] == SIDE_ON || sides[i+1] == sides[i])
			continue;

		if (neww->numpoints == MAX_POINTS_ON_FIXED_WINDING)
		{
			FreeStackWinding (neww, stack);
			return in;		// can't chop -- fall back to original
		}

	// generate a split point
		DVector& p2 = in->points[(i+1)%in->numpoints];

		dot = dists[i] / (dists[i]-dists[i+1]);
		for (j=0 ; j<3 ; j++)
		{	// avoid round off error when possible
			if (split->normal[j] == 1)
				mid[j] = split->dist;
			else if (split->normal[j] == -1)
				mid[j] = -split->dist;
			else
				mid[j] = p1[j] + dot*(p2[j]-p1[j]);
		}

		VectorCopy (mid, neww->points[neww->numpoints]);
		neww->numpoints++;
	}

// free the original winding
	FreeStackWinding (in, stack);

	return neww;
}

#ifdef _WIN32
#pragma warning (default:4701)
#endif

/*
==============
ClipToSeperators

Source, pass, and target are an ordering of portals.

Generates seperating planes canidates by taking two points from source and one
point from pass, and clips target by them.

If target is totally clipped away, that portal can not be seen through.

Normal clip keeps target on the same side as pass, which is correct if the
order goes source, pass, target.  If the order goes pass, source, target then
flipclip should be set.

The source lies in sourceplane and winds counterclockwise around its normal,
like every portal winding. The side of a candidate plane the source is on comes
from the side of sourceplane the pass point is on.
==============
*/
template <typename Fn>
static void ForEachSeperator (winding_t *source, const plane_t *sourceplane, winding_t *pass, bool flipclip, Fn fn)
{
	int			i, j, k, l;
	plane_t		plane;
	DVector		v1, v2;
	double		d;
	double		length;
	int			counts[3];
	double		heights[MAX_POINTS_ON_WINDING];

	for (j=0 ; j<pass->numpoints ; j++)
		heights[j] = DotProduct (pass->points[j], sourceplane->normal) - sourceplane->dist;

// check all combinations
	for (i=0 ; i<source->numpoints ; i++)
	{
		l = (i+1)%source->numpoints;
		VectorSubtract (source->points[l] , source->points[i], v1);

	// fing a vertex of pass that makes a plane that puts all of the
	// vertexes of pass on the front side and all of the vertexes of
	// source on the back side
		for (j=0 ; j<pass->numpoints ; j++)
		{
			if (heights[j] >= -ON_VIS_EPSILON && heights[j] <= ON_VIS_EPSILON)
				continue;		// planar with source portal

			VectorSubtract (pass->points[j], source->points[i], v2);

			plane.normal[0] = v1[1]*v2[2] - v1[2]*v2[1];
			plane.normal[1] = v1[2]*v2[0] - v1[0]*v2[2];
			plane.normal[2] = v1[0]*v2[1] - v1[1]*v2[0];

		// if points don't make a valid plane, skip it

			length = plane.normal[0] * plane.normal[0]
			+ plane.normal[1] * plane.normal[1]
			+ plane.normal[2] * plane.normal[2];

			if (length < ON_VIS_EPSILON)
				continue;

			length = 1/sqrt(length);

			plane.normal[0] *= length;
			plane.normal[1] *= length;
			plane.normal[2] *= length;

			plane.dist = DotProduct (pass->points[j], plane.normal);

		//
		// flip the normal if the source portal is backwards
		//
			if (heights[j] < 0)
			{
				VectorSubtract (vec3_dorigin, plane.normal, plane.normal);
				plane.dist = -plane.dist;
			}

		//
		// if all of the pass portal points are now on the positive side,
		// this is the seperating plane
		//
			counts[0] = counts[1] = counts[2] = 0;
			for (k=0 ; k<pass->numpoints ; k++)
			{
				if (k==j)
					continue;
				d = DotProduct (pass->points[k], plane.normal) - plane.dist;
				if (d < -ON_VIS_EPSILON)
					break;
				else if (d > ON_VIS_EPSILON)
					counts[0]++;
				else
					counts[2]++;
			}
			if (k != pass->numpoints)
				continue;	// points on negative side, not a seperating plane

			if (!counts[0])
				continue;	// planar with seperating plane

		//
		// flip the normal if we want the back side
		//
			if (flipclip)
			{
				VectorSubtract (vec3_dorigin, plane.normal, plane.normal);
				plane.dist = -plane.dist;
			}

			if (!fn (plane))
				return;
		}
	}
}

winding_t	*ClipToSeperators (winding_t *source, const plane_t *sourceplane, winding_t *pass, winding_t *target, bool flipclip, pstack_t *stack)
{
	ForEachSeperator (source, sourceplane, pass, flipclip, [&]( plane_t &plane )
	{
		target = ChopWinding (target, stack, &plane);
		return target != NULL;
	} );
	return target;
}

// Returns the plane count, or -1 past MAX_SEPARATORS
static int FindSeperators (winding_t *source, const plane_t *sourceplane, winding_t *pass, bool flipclip, plane_t *planes)
{
	int count = 0;
	ForEachSeperator (source, sourceplane, pass, flipclip, [&]( plane_t &plane )
	{
		if (count == MAX_SEPARATORS)
		{
			count = -1;
			return false;
		}
		planes[count++] = plane;
		return true;
	} );
	return count;
}

//-----------------------------------------------------------------------------
// Clips a portal beyond prev by the planes between prev's source and pass,
// both orders. Found once per pass and kept in prev
//-----------------------------------------------------------------------------
static winding_t *ClipToPrevSeperators (threaddata_t *thread, pstack_t *prev, winding_t *target, pstack_t *stack)
{
	const plane_t *baseplane = &thread->pstack_head.portalplane;
	if (!prev->sepstate)
	{
		int n0 = FindSeperators (prev->source, baseplane, prev->pass, false, prev->seps[0]);
		int n1 = n0 < 0 ? -1 : FindSeperators (prev->pass, &prev->portalplane, prev->source, true, prev->seps[1]);
		prev->numseps[0] = n0;
		prev->numseps[1] = n1;
		prev->sepstate = ( n0 < 0 || n1 < 0 ) ? 2 : 1;
	}

	if (prev->sepstate == 2)
	{
		// too many to keep
		target = ClipToSeperators (prev->source, baseplane, prev->pass, target, false, stack);
		if (!target)
			return NULL;
		return ClipToSeperators (prev->pass, &prev->portalplane, prev->source, target, true, stack);
	}

	for (int s = 0; s < 2; s++)
	{
		for (int i = 0; i < prev->numseps[s]; i++)
		{
			target = ChopWinding (target, stack, &prev->seps[s][i]);
			if (!target)
				return NULL;
		}
	}
	return target;
}

// p lies in plane and faces back through it
static bool PortalFacesBack (portal_t *p, const plane_t *plane)
{
	for (int i = 0; i < 3; i++)
	{
		if (fabs (p->plane.normal[i] + plane->normal[i]) > 0.01)
			return false;
	}
	winding_t *w = p->winding;
	for (int i = 0; i < w->numpoints; i++)
	{
		double d = DotProduct (w->points[i], plane->normal) - plane->dist;
		if (d > ON_VIS_EPSILON || d < -ON_VIS_EPSILON)
			return false;
	}
	return true;
}

// PortalCanSee from the base portal, worked out once per base portal
static bool BaseCanSee (threaddata_t *thread, int pnum)
{
	visthread_t *t = thread->t;
	int w = pnum >> 6;
	uint64 bit = 1ull << ( pnum & 63 );
	if (!( t->frontknown[w] & bit ))
	{
		t->frontknown[w] |= bit;
		if (PortalCanSee (thread->base, &portals[pnum]))
			t->front[w] |= bit;
		else
			t->front[w] &= ~bit;
	}
	return ( t->front[w] & bit ) != 0;
}

// The tests RecursiveLeafFlow runs on a portal of the leaf past prev
static bool PortalVisibleThrough (threaddata_t *thread, pstack_t *prev, portal_t *p)
{
	pstack_t	stack;
	plane_t		backplane;

	stack.freewindings[0] = 1;
	stack.freewindings[1] = 1;
	stack.freewindings[2] = 1;

	winding_t *pass = ChopWinding (p->winding, &stack, &thread->pstack_head.portalplane);
	if (!pass)
		return false;
	pass = ChopWinding (pass, &stack, &prev->portalplane);
	if (!pass)
		return false;

	VectorSubtract (vec3_dorigin, p->plane.normal, backplane.normal);
	backplane.dist = -p->plane.dist;
	winding_t *source = ChopWinding (prev->source, &stack, &backplane);
	if (!source)
		return false;

	pass = ClipToPrevSeperators (thread, prev, pass, &stack);
	if (!pass)
		return false;
	source = ClipToSeperators (pass, &p->plane, prev->pass, source, false, &stack);
	if (!source)
		return false;
	source = ClipToSeperators (prev->pass, &prev->portalplane, pass, source, true, &stack);
	return source != NULL;
}

//-----------------------------------------------------------------------------
// Cuts the mightsee of every frame down to the clusters that still have a
// portal in view through that frame's opening. A portal out of view at one
// frame is out of view at every frame below it.
//-----------------------------------------------------------------------------
static void RefineChain (threaddata_t *thread, pstack_t *last)
{
	visthread_t *t = thread->t;
	memset (t->candidates, 0xff, PortalQwords() * sizeof (uint64));

	pstack_t *above = &thread->pstack_head;
	for (pstack_t *g = above->next; g; g = g->next)
	{
		uint64 *might = g->mightsee;
		if (g->refined)
		{
			for (int j = 0; j < leafqwords; j++)
				might[j] &= above->mightsee[j];
		}
		else
		{
			for (int j = 0; j < leafqwords; j++)
			{
				uint64 m = might[j] & above->mightsee[j];
				uint64 left = m;
				while (left)
				{
					unsigned long bit;
					_BitScanForward64 (&bit, left);
					left &= left - 1;

					int cluster = ( j << 6 ) + bit;
					bool inview = false;
					leaf_t *leaf = &leafs[cluster];
					for (int i = 0; i < leaf->portals.Count() && !inview; i++)
					{
						// the portals into the cluster are the reverses of its own
						int qnum = (int)( leaf->portals[i] - portals ) ^ 1;
						if (!TestBit64 (t->candidates, qnum))
							continue;
						portal_t *q = &portals[qnum];
						if (BaseCanSee (thread, qnum) && !PortalFacesBack (q, &g->portalplane))
						{
							thread->refinework++;
							inview = PortalVisibleThrough (thread, g, q);
						}
						if (!inview)
							ClearBit64 (t->candidates, qnum);
					}
					if (!inview)
						m &= ~( 1ull << bit );
				}
				might[j] = m;
			}
			g->refined = true;
		}
		g->mightcount = 0;

		if (g == last)
			break;
		above = g;
	}
}


class CPortalTrace
{
public:
	CUtlVector<DVector>	m_list;
	CThreadFastMutex	m_mutex;
} g_PortalTrace;

void WindingCenter (winding_t *w, DVector &center)
{
	int		i;
	double	scale;

	VectorCopy (vec3_dorigin, center);
	for (i=0 ; i<w->numpoints ; i++)
		VectorAdd (w->points[i], center, center);

	scale = 1.0/w->numpoints;
	VectorScale (center, scale, center);
}

DVector ClusterCenter( int cluster )
{
	DVector mins, maxs;
	ClearBounds(mins, maxs);
	int count = leafs[cluster].portals.Count();
	for ( int i = 0; i < count; i++ )
	{
		winding_t *w = leafs[cluster].portals[i]->winding;
		for ( int j = 0; j < w->numpoints; j++ )
		{
			AddPointToBounds( w->points[j], mins, maxs );
		}
	}
	return (mins + maxs) * 0.5;
}


void DumpPortalTrace( pstack_t *pStack )
{
	AUTO_LOCK(g_PortalTrace.m_mutex);
	if ( g_PortalTrace.m_list.Count() )
		return;

	Warning("Dumped cluster trace!!!\n");
	DVector	mid;
	mid = ClusterCenter( g_TraceClusterStart );
	g_PortalTrace.m_list.AddToTail(mid);
	for ( ; pStack != NULL; pStack = pStack->next )
	{
		winding_t *w = pStack->pass ? pStack->pass : pStack->portal->winding;
		WindingCenter (w, mid);
		g_PortalTrace.m_list.AddToTail(mid);
		for ( int i = 0; i < w->numpoints; i++ )
		{
			g_PortalTrace.m_list.AddToTail(w->points[i]);
			g_PortalTrace.m_list.AddToTail(mid);
		}
		for ( int i = 0; i < w->numpoints; i++ )
		{
			g_PortalTrace.m_list.AddToTail(w->points[i]);
		}
		g_PortalTrace.m_list.AddToTail(w->points[0]);
		g_PortalTrace.m_list.AddToTail(mid);
	}
	mid = ClusterCenter( g_TraceClusterStop );
	g_PortalTrace.m_list.AddToTail(mid);
}

void WritePortalTrace( const char *source )
{
	FILE	*linefile;
	char	filename[1024];

	if ( !g_PortalTrace.m_list.Count() )
	{
		Warning("No trace generated from %d to %d\n", g_TraceClusterStart, g_TraceClusterStop );
		return;
	}

	sprintf (filename, "%s.lin", source);
	linefile = fopen (filename, "w");
	if (!linefile)
		Error ("Couldn't open %s\n", filename);

	for ( int i = 0; i < g_PortalTrace.m_list.Count(); i++ )
	{
		DVector p = g_PortalTrace.m_list[i];
		fprintf (linefile, "%f %f %f\n", p[0], p[1], p[2]);
	}
	fclose (linefile);
	Warning("Wrote %s!!!\n", filename);
}

/*
==================
RecursiveLeafFlow

Flood fill through the leafs
If src_portal is NULL, this is the originating leaf
==================
*/
void RecursiveLeafFlow (int leafnum, threaddata_t *thread, pstack_t *prevstack)
{
	pstack_t	stack;
	portal_t	*p;
	plane_t		backplane;
	leaf_t 		*leaf;
	int			i, j;
	int			pnum;


	if ( leafnum == g_TraceClusterStop )
	{
		DumpPortalTrace(&thread->pstack_head);
		return;
	}

	visthread_t	*t = thread->t;
	bool convex = s_ClusterConvex[leafnum];
	if ( convex && TestBit64( t->chain, leafnum ) )
		return;

	thread->c_chains++;

	uint64 *vis = (uint64 *)thread->base->portalvis;
	SetBit64( vis, leafnum );

	if ( g_TraceClusterStart < 0 && prevstack->pass && prevstack->mightcount > 0
		&& thread->tested / 2 >= prevstack->mightcount + thread->refinework )
		RefineChain( thread, prevstack );

	leaf = &leafs[leafnum];

	prevstack->next = &stack;

	stack.next = NULL;
	stack.leaf = leaf;
	stack.portal = NULL;
	stack.mightsee = MightAtDepth( t, ++thread->depth );

	if ( convex )
		SetBit64( t->chain, leafnum );

	uint64 *might = stack.mightsee;

	// check all portals for flowing into other leafs
	for (i=0 ; i<leaf->portals.Count() ; i++)
	{

		p = leaf->portals[i];
		pnum = p - portals;

		if ( !TestBit64( prevstack->mightsee, p->leaf ) )
		{
			continue;	// can't possibly see it
		}

		if ( !BaseCanSee( thread, pnum ) )
			continue;

		// if the portal can't see anything we haven't allready seen, skip it
		const uint64 *test = (const uint64 *)( p->status == stat_done ? p->portalvis : p->portalflood );
		const uint64 *prevmight = prevstack->mightsee;
		uint64 more = 0;
		int count = 0;
		for (j=0 ; j<leafqwords ; j++)
		{
			uint64 m = prevmight[j] & test[j];
			might[j] = m;
			more |= m & ~vis[j];
			count += (int)__popcnt64( m );
		}

		if ( !more )
		{	// can't see anything new
			continue;
		}

		// no line goes in through a plane and straight back out of it
		if ( prevstack->pass && PortalFacesBack( p, &prevstack->portalplane ) )
			continue;

		thread->tested++;

		// get plane of portal, point normal into the neighbor leaf
		stack.portalplane = p->plane;
		VectorSubtract (vec3_dorigin, p->plane.normal, backplane.normal);
		backplane.dist = -p->plane.dist;

		stack.portal = p;
		stack.next = NULL;
		stack.freewindings[0] = 1;
		stack.freewindings[1] = 1;
		stack.freewindings[2] = 1;
		stack.sepstate = 0;
		stack.refined = false;
		stack.mightcount = prevstack->mightcount + count;

		stack.pass = ChopWinding (p->winding, &stack, &thread->pstack_head.portalplane);
		if (!stack.pass)
			continue;

		if (prevstack->pass)
		{
			stack.pass = ChopWinding (stack.pass, &stack, &prevstack->portalplane);
			if (!stack.pass)
				continue;
		}

		stack.source = ChopWinding (prevstack->source, &stack, &backplane);
		if (!stack.source)
			continue;

		if (!prevstack->pass)
		{	// the second leaf can only be blocked if coplanar
			RecursiveLeafFlow (p->leaf, thread, &stack);
			continue;
		}

		stack.pass = ClipToPrevSeperators (thread, prevstack, stack.pass, &stack);
		if (!stack.pass)
			continue;

		// and the source to what sees through both passes
		stack.source = ClipToSeperators (stack.pass, &stack.portalplane, prevstack->pass, stack.source, false, &stack);
		if (!stack.source)
			continue;

		stack.source = ClipToSeperators (prevstack->pass, &prevstack->portalplane, stack.pass, stack.source, true, &stack);
		if (!stack.source)
			continue;

		// flow through it for real
		RecursiveLeafFlow (p->leaf, thread, &stack);
	}

	if ( convex )
		ClearBit64( t->chain, leafnum );
	thread->depth--;
}


/*
===============
PortalFlow

generates the portalvis bit vector
===============
*/
void PortalFlow (int iThread, int portalnum)
{
	threaddata_t	data;
	portal_t		*p;
	int				c_might, c_can;

	p = sorted_portals[portalnum];
	p->status = stat_working;

	c_might = CountBits64 ((uint64 *)p->portalflood, leafqwords);

	memset (&data, 0, sizeof(data));
	data.base = p;
	data.t = GetVisThread( iThread );
	visthread_t *t = data.t;
	memset (t->frontknown, 0, PortalQwords() * sizeof (uint64));

	data.pstack_head.portal = p;
	data.pstack_head.source = p->winding;
	data.pstack_head.portalplane = p->plane;
	data.pstack_head.mightsee = MightAtDepth( t, 0 );
	memcpy (data.pstack_head.mightsee, p->portalflood, leafbytes);

	// the cluster p leads out of
	int from = portals[(p - portals) ^ 1].leaf;
	if ( s_ClusterConvex[from] )
		SetBit64( t->chain, from );

	RecursiveLeafFlow (p->leaf, &data, &data.pstack_head);

	if ( s_ClusterConvex[from] )
		ClearBit64( t->chain, from );

	std::atomic_thread_fence (std::memory_order_release);
	p->status = stat_done;

	c_can = CountBits64 ((uint64 *)p->portalvis, leafqwords);

	qprintf ("portal:%4i  mightsee:%4i  cansee:%4i (%i chains)\n",
		(int)(p - portals),	c_might, c_can, data.c_chains);
}


/*
===============================================================================

This is a rough first-order aproximation that is used to trivially reject some
of the final calculations.


Calculates portalflood bit vectors

===============================================================================
*/

int		c_flood, c_vis;

//-----------------------------------------------------------------------------
// Whether a line could go through p and then tp
//-----------------------------------------------------------------------------
bool PortalCanSee (portal_t *p, portal_t *tp)
{
	int			k;
	double		d;
	winding_t	*w;

	// tp needs a point in front of p
	w = tp->winding;
	d = DotProduct (w->center, p->plane.normal) - p->plane.dist;
	if (d + w->radius <= ON_VIS_EPSILON)
		return false;
	if (d - w->radius <= ON_VIS_EPSILON)
	{
		for (k=0 ; k<w->numpoints ; k++)
		{
			d = DotProduct (w->points[k], p->plane.normal) - p->plane.dist;
			if (d > ON_VIS_EPSILON)
				break;
		}
		if (k == w->numpoints)
			return false;
	}

	// and p a point behind tp
	w = p->winding;
	d = DotProduct (w->center, tp->plane.normal) - tp->plane.dist;
	if (d - w->radius >= -ON_VIS_EPSILON)
		return false;
	if (d + w->radius >= -ON_VIS_EPSILON)
	{
		for (k=0 ; k<w->numpoints ; k++)
		{
			d = DotProduct (w->points[k], tp->plane.normal) - tp->plane.dist;
			if (d < -ON_VIS_EPSILON)
				break;
		}
		if (k == w->numpoints)
			return false;
	}

	//
	// if using radius visibility -- check to see if any portal points lie inside of the
	// radius given
	//
	if( g_bUseRadius )
	{
		DVector segment;
		double dist2, minDist2;

		w = tp->winding;
		minDist2 = DBL_MAX;			// stock uses 32000^2, too small for a bigger radius
		for( k = 0; k < w->numpoints; k++ )
		{
			VectorSubtract( w->points[k], p->origin, segment );
			dist2 = ( segment[0] * segment[0] ) + ( segment[1] * segment[1] ) + ( segment[2] * segment[2] );
			if( dist2 < minDist2 )
			{
				minDist2 = dist2;
			}
		}

		if( minDist2 > g_VisRadius )
			return false;
	}

	return true;
}

/*
==============
BasePortalVis

Floods clusters from the portal's neighbor, through the portals it can see
==============
*/
void BasePortalVis (int iThread, int portalnum)
{
	int			j;
	portal_t	*tp, *p;

	// get the portal
	p = portals+portalnum;

	//
	// allocate memory for bitwise vis solutions for this portal
	//
	p->portalflood = (byte*)malloc (leafbytes);
	memset (p->portalflood, 0, leafbytes);

	p->portalvis = (byte*)malloc (leafbytes);
	memset (p->portalvis, 0, leafbytes);

	visthread_t *t = GetVisThread( iThread );
	uint64 *front = t->front;
	memset (front, 0, PortalQwords() * sizeof (uint64));

	//
	// test the given portal against all of the portals in the map
	//
	for (j=0, tp = portals ; j<g_numdirected ; j++, tp++)
	{
		// don't test against itself
		if (j == portalnum)
			continue;

		if (PortalCanSee (p, tp))
			SetBit64 (front, j);
	}

	uint64 *flood = (uint64 *)p->portalflood;
	int count = 0;
	std::vector<int> &todo = t->flood;
	todo.clear();
	todo.push_back( p->leaf );
	while ( !todo.empty() )
	{
		int cluster = todo.back();
		todo.pop_back();
		if ( TestBit64( flood, cluster ) )
			continue;
		SetBit64( flood, cluster );
		count++;

		leaf_t *leaf = &leafs[cluster];
		for ( int i = 0; i < leaf->portals.Count(); i++ )
		{
			portal_t *q = leaf->portals[i];
			if ( TestBit64( front, (int)( q - portals ) ) && !TestBit64( flood, q->leaf ) )
				todo.push_back( q->leaf );
		}
	}

	p->nummightsee = count;
	c_flood += p->nummightsee;
}

//-----------------------------------------------------------------------------
// A cluster whose portals all lie behind each other's planes can't be left
// and entered again by one line
//-----------------------------------------------------------------------------
void CalcClusterShapes ()
{
	s_ClusterConvex = new bool[portalclusters];
	for (int c = 0; c < portalclusters; c++)
	{
		leaf_t *leaf = &leafs[c];
		bool convex = true;
		for (int a = 0; a < leaf->portals.Count() && convex; a++)
		{
			plane_t *plane = &leaf->portals[a]->plane;
			for (int b = 0; b < leaf->portals.Count() && convex; b++)
			{
				if (a == b)
					continue;
				winding_t *w = leaf->portals[b]->winding;
				for (int k = 0; k < w->numpoints; k++)
				{
					if (DotProduct (w->points[k], plane->normal) - plane->dist > ON_VIS_EPSILON)
					{
						convex = false;
						break;
					}
				}
			}
		}
		s_ClusterConvex[c] = convex;
	}
}
