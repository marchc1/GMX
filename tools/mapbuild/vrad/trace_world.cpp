#include "vrad.h"
#include "trace_world.h"
#include "trace_embree.h"
#include "gmx_stats.h"

CTraceWorld g_TraceWorld;
bool g_bEmbree = false;
bool g_bEmbreeSingle = false;

static thread_local RayTracingEnvironment *t_pCurrentEnv = NULL;

RayTracingEnvironment *CTraceWorld::CurrentEnv()
{
	return t_pCurrentEnv;
}

CTraceWorld::~CTraceWorld()
{
	for ( int i = 0; i < m_Cells.Count(); i++ )
	{
#ifdef VRAD_EMBREE
		Embree_FreeCell( m_Cells[i].m_pEmbree );
#endif
		delete m_Cells[i].m_pEnv;
	}
}

int CTraceWorld::FindOrAddCell( int x, int y, int z )
{
	for ( int i = 0; i < m_Cells.Count(); i++ )
	{
		if ( m_Cells[i].m_Key[0] == x && m_Cells[i].m_Key[1] == y && m_Cells[i].m_Key[2] == z )
			return i;
	}
	Cell &c = m_Cells[m_Cells.AddToTail()];
	c.m_Key[0] = x; c.m_Key[1] = y; c.m_Key[2] = z;
	c.m_Origin.Init( x * FRAME_SIZE, y * FRAME_SIZE, z * FRAME_SIZE );
	c.m_pEnv = new RayTracingEnvironment;
	return m_Cells.Count() - 1;
}

void CTraceWorld::CellRange( const DVector &mins, const DVector &maxs, int lo[3], int hi[3] )
{
	// a unit of slack so a triangle on a cell edge lands in both
	for ( int i = 0; i < 3; i++ )
	{
		lo[i] = (int)floor( ( mins[i] - 1.0 ) / FRAME_SIZE + 0.5 );
		hi[i] = (int)floor( ( maxs[i] + 1.0 ) / FRAME_SIZE + 0.5 );
	}
}

void CTraceWorld::AddTriangle( int32 id, const DVector &v0, const DVector &v1, const DVector &v2, const Vector &color )
{
	AddTriangle( id, v0, v1, v2, color, 0, -1 );
}

void CTraceWorld::AddTriangle( int32 id, const DVector &v0, const DVector &v1, const DVector &v2, const Vector &color, uint16 flags, int32 materialIndex )
{
	DVector mins = v0.Min( v1 ).Min( v2 );
	DVector maxs = v0.Max( v1 ).Max( v2 );
	int lo[3], hi[3];
	CellRange( mins, maxs, lo, hi );
	int32 worldTri = m_nWorldTris++;
	for ( int x = lo[0]; x <= hi[0]; x++ )
	for ( int y = lo[1]; y <= hi[1]; y++ )
	for ( int z = lo[2]; z <= hi[2]; z++ )
	{
		Cell &c = m_Cells[FindOrAddCell( x, y, z )];
		c.m_pEnv->AddTriangle( id, ToLocal( v0, c.m_Origin ), ToLocal( v1, c.m_Origin ), ToLocal( v2, c.m_Origin ), color, flags, materialIndex );
		c.m_WorldTriIds.AddToTail( worldTri );
	}
}

void CTraceWorld::AddAxisAlignedRectangularSolid( int32 id, const DVector &mins, const DVector &maxs, const Vector &color )
{
	int lo[3], hi[3];
	CellRange( mins, maxs, lo, hi );
	int added = 0;
	for ( int x = lo[0]; x <= hi[0]; x++ )
	for ( int y = lo[1]; y <= hi[1]; y++ )
	for ( int z = lo[2]; z <= hi[2]; z++ )
	{
		Cell &c = m_Cells[FindOrAddCell( x, y, z )];
		c.m_pEnv->AddAxisAlignedRectangularSolid( id, ToLocal( mins, c.m_Origin ), ToLocal( maxs, c.m_Origin ), color );
		// the box's triangles come in the same order in every cell
		int k = 0;
		while ( c.m_WorldTriIds.Count() < c.m_pEnv->OptimizedTriangleList.Count() )
			c.m_WorldTriIds.AddToTail( m_nWorldTris + k++ );
		added = MAX( added, k );
	}
	m_nWorldTris += added;
}

void CTraceWorld::SetupAccelerationStructure()
{
	for ( int i = 0; i < m_Cells.Count(); i++ )
	{
#ifdef VRAD_EMBREE
		if ( g_bEmbree )
		{
			// from the vertices, which the setup replaces with the intersection data. No KD tree
			m_Cells[i].m_pEmbree = Embree_BuildCell( m_Cells[i].m_pEnv );
			Embree_FinishEnv( m_Cells[i].m_pEnv );
			continue;
		}
#endif
		m_Cells[i].m_pEnv->SetupAccelerationStructure();
	}
	if ( m_Cells.Count() > 1 )
		Msg( "%d ray trace cells\n", m_Cells.Count() );
}

// passes each triangle to the real callback once per ray, however many cells it's in
class CCellTriangleCallback : public ITransparentTriangleCallback
{
public:
	CCellTriangleCallback( ITransparentTriangleCallback *pInner ) : m_pInner( pInner ), m_pIds( NULL ) {}

	virtual bool VisitTriangle_ShouldContinue( const TriIntersectData_t &triangle, const FourRays &rays, fltx4 *pHitMask, fltx4 *b0, fltx4 *b1, fltx4 *b2, int32 hitID )
	{
		int32 id = (*m_pIds)[hitID];
		int bits = TestSignSIMD( *pHitMask );
		uint32 mask[4];
		StoreUnalignedSIMD( (float *)mask, *pHitMask );
		for ( int i = 0; i < 4; i++ )
		{
			if ( !( ( bits >> i ) & 1 ) )
				continue;
			if ( m_Seen[i].Find( id ) != -1 )
				mask[i] = 0;
			else
				m_Seen[i].AddToTail( id );
		}
		fltx4 hitMask = LoadUnalignedSIMD( (float *)mask );
		if ( !TestSignSIMD( hitMask ) )
			return true;
		return m_pInner->VisitTriangle_ShouldContinue( triangle, rays, &hitMask, b0, b1, b2, hitID );
	}

	ITransparentTriangleCallback *m_pInner;
	const CUtlVector<int32> *m_pIds;
	CUtlVector<int32> m_Seen[4];
};

void CTraceWorld::TraceCell( Cell &cell, const FourRays &rays, fltx4 TMin, fltx4 TMax, RayTracingResult *out,
	int32 skip_id, ITransparentTriangleCallback *pCallback, bool bAnyHit )
{
#ifdef VRAD_EMBREE
	if ( cell.m_pEmbree )
	{
		Embree_Trace4Rays( cell.m_pEmbree, rays, TMin, TMax, out, skip_id, pCallback, bAnyHit );
		return;
	}
#endif
	cell.m_pEnv->Trace4Rays( rays, TMin, TMax, out, skip_id, pCallback );
}

void CTraceWorld::Trace4Rays( const DVector &frame, const FourRays &rays, fltx4 TMin, fltx4 TMax, TraceWorldResult *out,
	int32 skip_id, ITransparentTriangleCallback *pCallback, bool bAnyHit )
{
	if ( g_bGmxStats )
	{
		int active = TestSignSIMD( CmpLeSIMD( TMin, TMax ) );
		Stats_Count( STATS_RAYS, ( active & 1 ) + ( ( active >> 1 ) & 1 ) + ( ( active >> 2 ) & 1 ) + ( ( active >> 3 ) & 1 ) );
	}
	Trace4RaysCounted( frame, rays, TMin, TMax, out, skip_id, pCallback, bAnyHit );
}

void CTraceWorld::Trace4RaysCounted( const DVector &frame, const FourRays &rays, fltx4 TMin, fltx4 TMax, TraceWorldResult *out,
	int32 skip_id, ITransparentTriangleCallback *pCallback, bool bAnyHit )
{
	if ( m_Cells.Count() == 0 )
	{
		memset( out->m_Result.HitIds, 0xff, sizeof( out->m_Result.HitIds ) );
		out->m_Result.HitDistance = ReplicateX4( 1.0e23f );
		out->m_Result.surface_normal.DuplicateVector( Vector( 0, 0, 0 ) );
		for ( int i = 0; i < 4; i++ )
			out->m_pEnv[i] = NULL;
		return;
	}

	// the usual case, and every stock map: the ray is in the only cell's own coordinates
	if ( m_Cells.Count() == 1 && m_Cells[0].m_Origin == frame )
	{
		RayTracingEnvironment *pEnv = m_Cells[0].m_pEnv;
		t_pCurrentEnv = pEnv;
		if ( m_Cells[0].m_pEmbree )
		{
			if ( pCallback )
			{
				// Embree can offer a triangle more than once, the callback sees it once per ray
				CCellTriangleCallback cellCallback( pCallback );
				cellCallback.m_pIds = &m_Cells[0].m_WorldTriIds;
				TraceCell( m_Cells[0], rays, TMin, TMax, &out->m_Result, skip_id, &cellCallback, bAnyHit );
			}
			else
				TraceCell( m_Cells[0], rays, TMin, TMax, &out->m_Result, skip_id, NULL, bAnyHit );
		}
		else
			pEnv->Trace4Rays( rays, TMin, TMax, &out->m_Result, skip_id, pCallback );
		for ( int i = 0; i < 4; i++ )
			out->m_pEnv[i] = pEnv;
		return;
	}

	memset( out->m_Result.HitIds, 0xff, sizeof( out->m_Result.HitIds ) );
	float bestDist[4] = { 1.0e23f, 1.0e23f, 1.0e23f, 1.0e23f };
	for ( int i = 0; i < 4; i++ )
		out->m_pEnv[i] = NULL;
	Vector bestNormal[4];
	for ( int i = 0; i < 4; i++ )
		bestNormal[i].Init();

	// ray bounds in the frame
	DVector rmins( 1e30, 1e30, 1e30 ), rmaxs( -1e30, -1e30, -1e30 );
	for ( int i = 0; i < 4; i++ )
	{
		DVector o = ToDVector( rays.origin.Vec( i ) );
		DVector e = o + ToDVector( rays.direction.Vec( i ) ) * (double)SubFloat( TMax, i );
		AddPointToBounds( o, rmins, rmaxs );
		AddPointToBounds( e, rmins, rmaxs );
	}

	// A hit is in the cube of FRAME_SIZE around some cell's origin, and that cell's scene has the triangle.
	// So only cells whose cube the rays go through get traced, nearest first, each up to the hits so far
	struct CellVisit
	{
		int m_nCell;
		double m_flEnter;
	};
	CUtlVector<CellVisit> visits;
	for ( int c = 0; c < m_Cells.Count(); c++ )
	{
		Cell &cell = m_Cells[c];
		DVector delta = frame - cell.m_Origin;
		RayTracingEnvironment *pEnv = cell.m_pEnv;

		bool overlap = true;
		for ( int k = 0; k < 3; k++ )
		{
			if ( rmaxs[k] + delta[k] < pEnv->m_MinBound[k] - 1.0 || rmins[k] + delta[k] > pEnv->m_MaxBound[k] + 1.0 )
				overlap = false;
		}
		if ( !overlap )
			continue;

		double enter = DBL_MAX;
		for ( int i = 0; i < 4; i++ )
		{
			DVector o = ToDVector( rays.origin.Vec( i ) ) + delta;
			DVector d = ToDVector( rays.direction.Vec( i ) );
			double t0 = SubFloat( TMin, i ), t1 = SubFloat( TMax, i );
			for ( int k = 0; k < 3 && t0 <= t1; k++ )
			{
				double lo = -FRAME_SIZE * 0.5, hi = FRAME_SIZE * 0.5;
				if ( d[k] == 0.0 )
				{
					if ( o[k] < lo || o[k] > hi )
						t1 = -1.0;
					continue;
				}
				double a = ( lo - o[k] ) / d[k], b = ( hi - o[k] ) / d[k];
				t0 = MAX( t0, MIN( a, b ) );
				t1 = MIN( t1, MAX( a, b ) );
			}
			if ( t0 <= t1 )
				enter = MIN( enter, t0 );
		}
		if ( enter == DBL_MAX )
			continue;

		int v = 0;
		while ( v < visits.Count() && visits[v].m_flEnter <= enter )
			v++;
		visits.InsertBefore( v );
		visits[v].m_nCell = c;
		visits[v].m_flEnter = enter;
	}

	CCellTriangleCallback cellCallback( pCallback );
	for ( int v = 0; v < visits.Count(); v++ )
	{
		float farthest = MAX( MAX( bestDist[0], bestDist[1] ), MAX( bestDist[2], bestDist[3] ) );
		if ( visits[v].m_flEnter > farthest )
			break;

		Cell &cell = m_Cells[visits[v].m_nCell];
		DVector delta = frame - cell.m_Origin;
		RayTracingEnvironment *pEnv = cell.m_pEnv;

		FourRays local = rays;
		Vector o[4];
		for ( int i = 0; i < 4; i++ )
			o[i] = ToVector( ToDVector( rays.origin.Vec( i ) ) + delta );
		local.origin.LoadAndSwizzle( o[0], o[1], o[2], o[3] );
		fltx4 cellTMax = MinSIMD( TMax, LoadUnalignedSIMD( bestDist ) );

		RayTracingResult r;
		t_pCurrentEnv = pEnv;
		cellCallback.m_pIds = &cell.m_WorldTriIds;
		TraceCell( cell, local, TMin, cellTMax, &r, skip_id, pCallback ? &cellCallback : NULL, bAnyHit );
		for ( int i = 0; i < 4; i++ )
		{
			if ( r.HitIds[i] != -1 && SubFloat( r.HitDistance, i ) < bestDist[i] )
			{
				bestDist[i] = SubFloat( r.HitDistance, i );
				out->m_Result.HitIds[i] = r.HitIds[i];
				out->m_pEnv[i] = pEnv;
				bestNormal[i] = r.surface_normal.Vec( i );
			}
		}
	}
	out->m_Result.HitDistance = LoadUnalignedSIMD( bestDist );
	out->m_Result.surface_normal.LoadAndSwizzle( bestNormal[0], bestNormal[1], bestNormal[2], bestNormal[3] );
}

void CTraceWorld::TraceSingleRay( const DVector &frame, const Vector &start, const Vector &end, RayTracingSingleResult *out, bool bAnyHit )
{
	FourRays rays;
	rays.origin.DuplicateVector( start );
	Vector dir = end - start;
	float len;
	if ( g_bEmbree )
	{
		// as the KD ray stream does it (FlushStreamEntry)
		rays.direction.DuplicateVector( dir );
		fltx4 len4 = rays.direction.length();
		rays.direction *= ReciprocalSaturateSIMD( len4 );
		len = SubFloat( len4, 0 );
	}
	else
	{
		len = VectorNormalize( dir );
		rays.direction.DuplicateVector( dir );
	}
	TraceWorldResult r;
	if ( g_bGmxStats )
		Stats_Count( STATS_RAYS, 1 );
	// the KD tracer gets four copies, as it always has. Embree only the first
	float tmax[4] = { len, -1.0f, -1.0f, -1.0f };
	fltx4 TMax = g_bEmbree ? LoadUnalignedSIMD( tmax ) : ReplicateX4( len );
	Trace4RaysCounted( frame, rays, Four_Zeros, TMax, &r, -1, NULL, bAnyHit );
	out->HitID = r.m_Result.HitIds[0];
	out->HitDistance = SubFloat( r.m_Result.HitDistance, 0 );
	out->ray_length = len;
	out->surface_normal = r.m_Result.surface_normal.Vec( 0 );
}

bool CTraceWorld::TraceSkyOcclusion( const DVector &frame, const FourRays &rays, fltx4 TMin, fltx4 TMax, fltx4 *pOcclusion,
	int32 skip_id, ITransparentTriangleCallback *pCallback )
{
#ifdef VRAD_EMBREE
	if ( !g_bEmbree || m_Cells.Count() != 1 || !( m_Cells[0].m_Origin == frame ) )
		return false;

	if ( g_bGmxStats )
	{
		int active = TestSignSIMD( CmpLeSIMD( TMin, TMax ) );
		Stats_Count( STATS_RAYS, ( active & 1 ) + ( ( active >> 1 ) & 1 ) + ( ( active >> 2 ) & 1 ) + ( ( active >> 3 ) & 1 ) );
	}

	Cell &cell = m_Cells[0];
	t_pCurrentEnv = cell.m_pEnv;
	if ( pCallback )
	{
		CCellTriangleCallback cellCallback( pCallback );
		cellCallback.m_pIds = &cell.m_WorldTriIds;
		Embree_TraceSky( cell.m_pEmbree, rays, TMin, TMax, pOcclusion, skip_id, &cellCallback );
	}
	else
		Embree_TraceSky( cell.m_pEmbree, rays, TMin, TMax, pOcclusion, skip_id, NULL );
	return true;
#else
	return false;
#endif
}

bool CTraceWorld::UsesEmbreeStream( const DVector &frame ) const
{
	return g_bEmbree && m_Cells.Count() == 1 && m_Cells[0].m_Origin == frame;
}

void CTraceWorld::AddToEmbreeStream( EmbreeRayStream &s, const Vector &start, const Vector &end, RayTracingSingleResult *out )
{
#ifdef VRAD_EMBREE
	if ( g_bGmxStats )
		Stats_Count( STATS_RAYS, 1 );
	Embree_AddToRayStream( m_Cells[0].m_pEmbree, s, start, end, out );
#endif
}

void CTraceWorld::FinishEmbreeStream( EmbreeRayStream &s )
{
#ifdef VRAD_EMBREE
	if ( m_Cells.Count() )
		Embree_FinishRayStream( m_Cells[0].m_pEmbree, s );
#endif
}
