#include "vrad.h"
#include "trace_embree.h"
#include <embree4/rtcore.h>

enum
{
	GEOM_OPAQUE = 0,	// no filter function: Embree's fast path
	GEOM_FILTERED,		// static props and transparent triangles
	GEOM_COUNT
};

struct EmbreeScene
{
	RTCScene m_Scene = NULL;	// NULL when it has no triangles
	// per geometry: primitive id -> triangle in the env
	CUtlVector<uint32> m_Prims[GEOM_COUNT];
};

struct EmbreeCell
{
	RayTracingEnvironment *m_pEnv = NULL;
	EmbreeScene m_World;
	EmbreeScene m_Sky;
};

static RTCDevice s_Device = NULL;

static void EmbreeError( void *, RTCError code, const char *str )
{
	Error( "Embree error %d: %s\n", (int)code, str ? str : "" );
}

// Embree builds on all cores. Tracing is plain function calls from vrad's own threads
static RTCDevice Device()
{
	if ( !s_Device )
	{
		s_Device = rtcNewDevice( NULL );
		if ( !s_Device )
			Error( "Embree: rtcNewDevice failed (%d)\n", (int)rtcGetDeviceError( NULL ) );
		rtcSetDeviceErrorFunction( s_Device, EmbreeError, NULL );
	}
	return s_Device;
}

static void BuildScene( EmbreeScene &s, RayTracingEnvironment *pEnv )
{
	if ( !s.m_Prims[GEOM_OPAQUE].Count() && !s.m_Prims[GEOM_FILTERED].Count() )
		return;

	s.m_Scene = rtcNewScene( Device() );
	rtcSetSceneFlags( s.m_Scene, RTC_SCENE_FLAG_FILTER_FUNCTION_IN_ARGUMENTS );
	rtcSetSceneBuildQuality( s.m_Scene, RTC_BUILD_QUALITY_HIGH );

	for ( int g = 0; g < GEOM_COUNT; g++ )
	{
		int n = s.m_Prims[g].Count();
		if ( !n )
			continue;

		RTCGeometry geom = rtcNewGeometry( Device(), RTC_GEOMETRY_TYPE_TRIANGLE );
		// four floats a vertex so Embree can load them whole
		float *pVerts = (float *)rtcSetNewGeometryBuffer( geom, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT3, 4 * sizeof( float ), 3 * n );
		unsigned *pIndices = (unsigned *)rtcSetNewGeometryBuffer( geom, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3, 3 * sizeof( unsigned ), n );
		for ( int t = 0; t < n; t++ )
		{
			CacheOptimizedTriangle &tri = pEnv->OptimizedTriangleList[s.m_Prims[g][t]];
			for ( int k = 0; k < 3; k++ )
			{
				const Vector &v = tri.Vertex( k );
				float *p = pVerts + 12 * t + 4 * k;
				p[0] = v.x;
				p[1] = v.y;
				p[2] = v.z;
				p[3] = 0.0f;
				pIndices[3 * t + k] = 3 * t + k;
			}
		}
		// the filter function is only called for these, and only if the query passes one
		if ( g == GEOM_FILTERED )
			rtcSetGeometryEnableFilterFunctionFromArguments( geom, true );
		rtcSetGeometryBuildQuality( geom, RTC_BUILD_QUALITY_HIGH );
		rtcCommitGeometry( geom );
		rtcAttachGeometryByID( s.m_Scene, geom, g );
		rtcReleaseGeometry( geom );
	}
	rtcCommitScene( s.m_Scene );
}

EmbreeCell *Embree_BuildCell( RayTracingEnvironment *pEnv )
{
	EmbreeCell *pCell = new EmbreeCell;
	pCell->m_pEnv = pEnv;

	for ( int t = 0; t < pEnv->OptimizedTriangleList.Count(); t++ )
	{
		const TriGeometryData_t &data = pEnv->OptimizedTriangleList[t].m_Data.m_GeometryData;
		bool bFiltered = ( data.m_nTriangleID & TRACE_ID_STATICPROP ) || ( data.m_nFlags & FCACHETRI_TRANSPARENT );
		// the sky scene never has a filter function
		EmbreeScene &scene = ( !bFiltered && ( data.m_nTriangleID & TRACE_ID_SKY ) ) ? pCell->m_Sky : pCell->m_World;
		scene.m_Prims[bFiltered ? GEOM_FILTERED : GEOM_OPAQUE].AddToTail( t );
	}
	BuildScene( pCell->m_World, pEnv );
	BuildScene( pCell->m_Sky, pEnv );
	return pCell;
}

void Embree_FreeCell( EmbreeCell *pCell )
{
	if ( !pCell )
		return;
	if ( pCell->m_World.m_Scene )
		rtcReleaseScene( pCell->m_World.m_Scene );
	if ( pCell->m_Sky.m_Scene )
		rtcReleaseScene( pCell->m_Sky.m_Scene );
	delete pCell;
}

void Embree_FinishEnv( RayTracingEnvironment *pEnv )
{
	int n = pEnv->OptimizedTriangleList.Count();
	CUtlVector<int32> all;
	all.SetCount( n );
	for ( int t = 0; t < n; t++ )
		all[t] = t;
	pEnv->CalculateTriangleListBounds( all.Base(), n, pEnv->m_MinBound, pEnv->m_MaxBound );
	for ( int t = 0; t < n; t++ )
		pEnv->OptimizedTriangleList[t].ChangeIntoIntersectionFormat();
}

namespace
{
	struct FilterContext
	{
		RTCRayQueryContext m_Context;	// first, Embree hands this pointer back
		EmbreeCell *m_pCell;
		int32 m_nSkip;
		ITransparentTriangleCallback *m_pCallback;
		const FourRays *m_pRays;
	};

	struct KDHit
	{
		fltx4 m_Hit, m_T, m_B0, m_B1, m_B2;
	};

	// the KD tracer's triangle test (raytrace.cpp), same ops in the same order, all four lanes.
	// Only for the callback: it wants the barycentrics
	void KDTest( const TriIntersectData_t &tri, const FourRays &rays, KDHit &out )
	{
		static const fltx4 eps = { 1.0e-10f, 1.0e-10f, 1.0e-10f, 1.0e-10f };
		static const fltx4 negEps = { -1.0e-10f, -1.0e-10f, -1.0e-10f, -1.0e-10f };

		FourVectors N;
		N.x = ReplicateX4( tri.m_flNx );
		N.y = ReplicateX4( tri.m_flNy );
		N.z = ReplicateX4( tri.m_flNz );
		fltx4 DDotN = rays.direction * N;
		fltx4 did_hit = OrSIMD( CmpGtSIMD( DDotN, eps ), CmpLtSIMD( DDotN, negEps ) );
		fltx4 numerator = SubSIMD( ReplicateX4( tri.m_flD ), rays.origin * N );
		fltx4 isect_t = DivSIMD( numerator, DDotN );
		did_hit = AndSIMD( did_hit, CmpGtSIMD( isect_t, eps ) );

		fltx4 hitc1 = AddSIMD( rays.origin[tri.m_nCoordSelect0], MulSIMD( isect_t, rays.direction[tri.m_nCoordSelect0] ) );
		fltx4 hitc2 = AddSIMD( rays.origin[tri.m_nCoordSelect1], MulSIMD( isect_t, rays.direction[tri.m_nCoordSelect1] ) );

		fltx4 B0 = MulSIMD( ReplicateX4( tri.m_ProjectedEdgeEquations[0] ), hitc1 );
		B0 = AddSIMD( B0, MulSIMD( ReplicateX4( tri.m_ProjectedEdgeEquations[1] ), hitc2 ) );
		B0 = AddSIMD( B0, ReplicateX4( tri.m_ProjectedEdgeEquations[2] ) );
		did_hit = AndSIMD( did_hit, CmpGeSIMD( B0, eps ) );

		fltx4 B1 = MulSIMD( ReplicateX4( tri.m_ProjectedEdgeEquations[3] ), hitc1 );
		B1 = AddSIMD( B1, MulSIMD( ReplicateX4( tri.m_ProjectedEdgeEquations[4] ), hitc2 ) );
		B1 = AddSIMD( B1, ReplicateX4( tri.m_ProjectedEdgeEquations[5] ) );
		did_hit = AndSIMD( did_hit, CmpGeSIMD( B1, eps ) );

		fltx4 B2 = AddSIMD( B1, B0 );
		did_hit = AndSIMD( did_hit, CmpLeSIMD( B2, Four_Ones ) );

		out.m_Hit = did_hit;
		out.m_T = isect_t;
		out.m_B0 = B0;
		out.m_B1 = B1;
		out.m_B2 = SubSIMD( Four_Ones, B2 );
	}

	// Only static props and transparent triangles come here (the filtered geometry), only in the world scene.
	// A hit on the skipped prop is dropped. The callback sees the transparent ones one lane at a time and
	// can let the ray go on. The ray's id is its lane in the FourRays
	void Filter( const RTCFilterFunctionNArguments *args )
	{
		FilterContext *pCtx = (FilterContext *)args->context;
		EmbreeCell *pCell = pCtx->m_pCell;
		for ( unsigned i = 0; i < args->N; i++ )
		{
			if ( args->valid[i] != -1 )
				continue;

			unsigned tri = pCell->m_World.m_Prims[GEOM_FILTERED][RTCHitN_primID( args->hit, args->N, i )];
			const TriIntersectData_t &data = pCell->m_pEnv->OptimizedTriangleList[tri].m_Data.m_IntersectData;
			if ( data.m_nTriangleID == pCtx->m_nSkip )
			{
				args->valid[i] = 0;
				continue;
			}
			if ( !pCtx->m_pCallback || !( data.m_nFlags & FCACHETRI_TRANSPARENT ) )
				continue;

			unsigned lane = RTCRayN_id( args->ray, args->N, i ) & 3;
			KDHit kd;
			KDTest( data, *pCtx->m_pRays, kd );
			if ( !( ( TestSignSIMD( kd.m_Hit ) >> lane ) & 1 ) )
			{
				args->valid[i] = 0;
				continue;
			}

			uint32 mask[4] = { 0, 0, 0, 0 };
			mask[lane] = 0xffffffff;
			fltx4 hitMask = LoadUnalignedSIMD( (float *)mask );
			// the KD tracer's order
			if ( pCtx->m_pCallback->VisitTriangle_ShouldContinue( data, *pCtx->m_pRays, &hitMask, &kd.m_B1, &kd.m_B2, &kd.m_B0, tri ) )
				args->valid[i] = 0;
		}
	}

	// the lanes Embree can trace: finite origin, direction and range, TMin <= TMax. Returns whether there are any
	int ValidLanes( const FourRays &rays, fltx4 TMin, fltx4 TMax, int valid[4] )
	{
		static const fltx4 big = { 1.0e36f, 1.0e36f, 1.0e36f, 1.0e36f };
		// squares, so NaN and infinity fail the compare
		fltx4 ok = CmpLeSIMD( TMin, TMax );
		ok = AndSIMD( ok, CmpLtSIMD( MulSIMD( TMax, TMax ), big ) );
		ok = AndSIMD( ok, CmpLtSIMD( MulSIMD( rays.origin.x, rays.origin.x ), big ) );
		ok = AndSIMD( ok, CmpLtSIMD( MulSIMD( rays.origin.y, rays.origin.y ), big ) );
		ok = AndSIMD( ok, CmpLtSIMD( MulSIMD( rays.origin.z, rays.origin.z ), big ) );
		ok = AndSIMD( ok, CmpLtSIMD( MulSIMD( rays.direction.x, rays.direction.x ), big ) );
		ok = AndSIMD( ok, CmpLtSIMD( MulSIMD( rays.direction.y, rays.direction.y ), big ) );
		ok = AndSIMD( ok, CmpLtSIMD( MulSIMD( rays.direction.z, rays.direction.z ), big ) );

		int bits = TestSignSIMD( ok );
		for ( int i = 0; i < 4; i++ )
			valid[i] = ( ( bits >> i ) & 1 ) ? -1 : 0;
		return bits;
	}

	void FillRay4( RTCRay4 &r, const FourRays &rays, fltx4 TMin, fltx4 TMax, const int valid[4] )
	{
		StoreUnalignedSIMD( r.org_x, rays.origin.x );
		StoreUnalignedSIMD( r.org_y, rays.origin.y );
		StoreUnalignedSIMD( r.org_z, rays.origin.z );
		StoreUnalignedSIMD( r.dir_x, rays.direction.x );
		StoreUnalignedSIMD( r.dir_y, rays.direction.y );
		StoreUnalignedSIMD( r.dir_z, rays.direction.z );
		StoreUnalignedSIMD( r.tnear, TMin );
		StoreUnalignedSIMD( r.tfar, TMax );
		for ( int i = 0; i < 4; i++ )
		{
			r.time[i] = 0.0f;
			r.mask[i] = 0xffffffff;
			r.id[i] = i;
			r.flags[i] = 0;
			if ( !valid[i] )
			{
				// whatever the caller had in a lane Embree ignores, keep NaN out of its SIMD
				r.org_x[i] = r.org_y[i] = r.org_z[i] = 0.0f;
				r.dir_x[i] = r.dir_y[i] = r.dir_z[i] = 0.5f;
				r.tnear[i] = r.tfar[i] = 0.0f;
			}
		}
	}

	void InitHit4( RTCRayHit4 &rh )
	{
		for ( int i = 0; i < 4; i++ )
		{
			rh.hit.geomID[i] = RTC_INVALID_GEOMETRY_ID;
			rh.hit.primID[i] = RTC_INVALID_GEOMETRY_ID;
			rh.hit.instID[0][i] = RTC_INVALID_GEOMETRY_ID;
		}
	}

	void LoadLane( RTCRay &one, const RTCRay4 &r, int i )
	{
		one.org_x = r.org_x[i]; one.org_y = r.org_y[i]; one.org_z = r.org_z[i];
		one.dir_x = r.dir_x[i]; one.dir_y = r.dir_y[i]; one.dir_z = r.dir_z[i];
		one.tnear = r.tnear[i];
		one.tfar = r.tfar[i];
		one.time = 0.0f;
		one.mask = 0xffffffff;
		one.id = i;
		one.flags = 0;
	}

	// Everything a query on one FourRays needs
	struct Query
	{
		Query( EmbreeCell *pCell, const FourRays &rays, fltx4 TMin, fltx4 TMax, int32 skip_id, ITransparentTriangleCallback *pCallback )
		{
			rtcInitRayQueryContext( &m_Ctx.m_Context );
			m_Ctx.m_pCell = pCell;
			m_Ctx.m_nSkip = skip_id;
			m_Ctx.m_pCallback = pCallback;
			m_Ctx.m_pRays = &rays;
			// only what the filter function does is worth leaving the fast path for
			m_bFilter = skip_id != -1 || pCallback != NULL;
			// the same direction octant: packet traversal pays
			m_bCoherent = rays.CalculateDirectionSignMask() != -1;
			m_bAny = ValidLanes( rays, TMin, TMax, m_Valid ) != 0;
		}

		FilterContext m_Ctx;
		alignas( 16 ) int m_Valid[4];
		bool m_bFilter;
		bool m_bCoherent;
		bool m_bAny;
	};

	template <class Args>
	void InitArgs( Args &args, Query &q, bool bFilter )
	{
		args.context = &q.m_Ctx.m_Context;
		args.flags = q.m_bCoherent ? RTC_RAY_QUERY_FLAG_COHERENT : RTC_RAY_QUERY_FLAG_INCOHERENT;
		args.filter = NULL;
		if ( bFilter )
			args.filter = Filter;
	}

	// any hit: the lanes hit come back with tfar < 0. -embree1 does it a ray at a time
	void Occluded4( RTCScene scene, const int valid[4], RTCRay4 &r, RTCOccludedArguments &args )
	{
		if ( !g_bEmbreeSingle )
		{
			rtcOccluded4( valid, scene, &r, &args );
			return;
		}
		for ( int i = 0; i < 4; i++ )
		{
			if ( !valid[i] )
				continue;
			RTCRay one;
			LoadLane( one, r, i );
			rtcOccluded1( scene, &one, &args );
			r.tfar[i] = one.tfar;
		}
	}

	// closest hit: the lanes hit have a geomID and tfar is the distance
	void Intersect4( RTCScene scene, const int valid[4], RTCRayHit4 &rh, RTCIntersectArguments &args )
	{
		if ( !g_bEmbreeSingle )
		{
			rtcIntersect4( valid, scene, &rh, &args );
			return;
		}
		for ( int i = 0; i < 4; i++ )
		{
			if ( !valid[i] )
				continue;
			RTCRayHit one;
			LoadLane( one.ray, rh.ray, i );
			one.hit.geomID = RTC_INVALID_GEOMETRY_ID;
			one.hit.primID = RTC_INVALID_GEOMETRY_ID;
			one.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
			rtcIntersect1( scene, &one, &args );
			rh.ray.tfar[i] = one.ray.tfar;
			rh.hit.geomID[i] = one.hit.geomID;
			rh.hit.primID[i] = one.hit.primID;
		}
	}

	// the world, then the sky for the lanes it left alone. Hit lanes have tfar < 0
	void OccludedBoth( EmbreeCell *pCell, Query &q, RTCRay4 &r )
	{
		RTCOccludedArguments args;
		rtcInitOccludedArguments( &args );
		if ( pCell->m_World.m_Scene )
		{
			InitArgs( args, q, q.m_bFilter );
			Occluded4( pCell->m_World.m_Scene, q.m_Valid, r, args );
		}
		if ( pCell->m_Sky.m_Scene )
		{
			alignas( 16 ) int open[4];
			int any = 0;
			for ( int i = 0; i < 4; i++ )
			{
				open[i] = ( q.m_Valid[i] && r.tfar[i] >= 0.0f ) ? -1 : 0;
				any |= open[i];
			}
			if ( any )
			{
				InitArgs( args, q, false );
				Occluded4( pCell->m_Sky.m_Scene, open, r, args );
			}
		}
	}
}

void Embree_Trace4Rays( EmbreeCell *pCell, const FourRays &rays, fltx4 TMin, fltx4 TMax, RayTracingResult *out,
	int32 skip_id, ITransparentTriangleCallback *pCallback, bool bAnyHit )
{
	memset( out->HitIds, 0xff, sizeof( out->HitIds ) );
	float dist[4] = { 1.0e23f, 1.0e23f, 1.0e23f, 1.0e23f };
	Vector normal[4];
	for ( int i = 0; i < 4; i++ )
		normal[i].Init();

	Query q( pCell, rays, TMin, TMax, skip_id, pCallback );
	if ( q.m_bAny )
	{
		if ( bAnyHit )
		{
			RTCRay4 r;
			FillRay4( r, rays, TMin, TMax, q.m_Valid );
			OccludedBoth( pCell, q, r );
			for ( int i = 0; i < 4; i++ )
			{
				if ( q.m_Valid[i] && r.tfar[i] < 0.0f )
				{
					out->HitIds[i] = 0;
					dist[i] = 0.0f;
				}
			}
		}
		else
		{
			RTCRayHit4 rh;
			FillRay4( rh.ray, rays, TMin, TMax, q.m_Valid );
			InitHit4( rh );
			int32 tri[4] = { -1, -1, -1, -1 };

			if ( pCell->m_World.m_Scene )
			{
				RTCIntersectArguments args;
				rtcInitIntersectArguments( &args );
				InitArgs( args, q, q.m_bFilter );
				Intersect4( pCell->m_World.m_Scene, q.m_Valid, rh, args );
				for ( int i = 0; i < 4; i++ )
				{
					if ( q.m_Valid[i] && rh.hit.geomID[i] != RTC_INVALID_GEOMETRY_ID )
						tri[i] = pCell->m_World.m_Prims[rh.hit.geomID[i]][rh.hit.primID[i]];
					rh.hit.geomID[i] = RTC_INVALID_GEOMETRY_ID;
				}
			}
			if ( pCell->m_Sky.m_Scene )
			{
				// only what's closer than the world hit
				RTCIntersectArguments args;
				rtcInitIntersectArguments( &args );
				InitArgs( args, q, false );
				Intersect4( pCell->m_Sky.m_Scene, q.m_Valid, rh, args );
				for ( int i = 0; i < 4; i++ )
				{
					if ( q.m_Valid[i] && rh.hit.geomID[i] != RTC_INVALID_GEOMETRY_ID )
						tri[i] = pCell->m_Sky.m_Prims[rh.hit.geomID[i]][rh.hit.primID[i]];
				}
			}

			auto &tris = pCell->m_pEnv->OptimizedTriangleList;
			for ( int i = 0; i < 4; i++ )
			{
				if ( tri[i] < 0 )
					continue;
				const TriIntersectData_t &data = tris[tri[i]].m_Data.m_IntersectData;
				out->HitIds[i] = tri[i];
				dist[i] = rh.ray.tfar[i];
				normal[i].Init( data.m_flNx, data.m_flNy, data.m_flNz );
			}
		}
	}

	out->HitDistance = LoadUnalignedSIMD( dist );
	out->surface_normal.LoadAndSwizzle( normal[0], normal[1], normal[2], normal[3] );
}

void Embree_TraceSky( EmbreeCell *pCell, const FourRays &rays, fltx4 TMin, fltx4 TMax, fltx4 *pOcclusion,
	int32 skip_id, ITransparentTriangleCallback *pCallback )
{
	float occlusion[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

	Query q( pCell, rays, TMin, TMax, skip_id, pCallback );
	if ( q.m_bAny && pCell->m_World.m_Scene )
	{
		RTCRayHit4 rh;
		FillRay4( rh.ray, rays, TMin, TMax, q.m_Valid );
		InitHit4( rh );

		// the sky is closest hit: nothing past it counts. Where a ray hits it, tfar is now that distance
		if ( pCell->m_Sky.m_Scene )
		{
			RTCIntersectArguments args;
			rtcInitIntersectArguments( &args );
			InitArgs( args, q, false );
			Intersect4( pCell->m_Sky.m_Scene, q.m_Valid, rh, args );

			// a world face in the same plane as the sky face is a tie, and the sky wins it, like in the closest
			// hit query. The occlusion test below counts a hit at tfar, so stop just short of it
			for ( int i = 0; i < 4; i++ )
			{
				if ( q.m_Valid[i] && rh.hit.geomID[i] != RTC_INVALID_GEOMETRY_ID )
					rh.ray.tfar[i] *= 1.0f - 2.0e-6f;
			}
		}

		// anything else before that blocks the ray, whichever is closest
		RTCOccludedArguments args;
		rtcInitOccludedArguments( &args );
		InitArgs( args, q, q.m_bFilter );
		Occluded4( pCell->m_World.m_Scene, q.m_Valid, rh.ray, args );
		for ( int i = 0; i < 4; i++ )
		{
			if ( q.m_Valid[i] && rh.ray.tfar[i] < 0.0f )
				occlusion[i] = 1.0f;
		}
	}
	*pOcclusion = LoadUnalignedSIMD( occlusion );
}

static void FlushBucket( EmbreeCell *pCell, EmbreeRayStream &s, int b )
{
	int n = s.m_nCount[b];
	if ( !n )
		return;
	s.m_nCount[b] = 0;

	bool occluded[4] = { false, false, false, false };
	RTCOccludedArguments args;
	rtcInitOccludedArguments( &args );

	if ( n == 1 )
	{
		RTCRay r;
		r.org_x = s.m_Org[b][0][0]; r.org_y = s.m_Org[b][1][0]; r.org_z = s.m_Org[b][2][0];
		r.dir_x = s.m_Dir[b][0][0]; r.dir_y = s.m_Dir[b][1][0]; r.dir_z = s.m_Dir[b][2][0];
		r.tnear = 0.0f;
		r.tfar = s.m_Len[b][0];
		r.time = 0.0f;
		r.mask = 0xffffffff;
		r.id = 0;
		r.flags = 0;
		if ( pCell->m_World.m_Scene )
			rtcOccluded1( pCell->m_World.m_Scene, &r, &args );
		if ( r.tfar >= 0.0f && pCell->m_Sky.m_Scene )
			rtcOccluded1( pCell->m_Sky.m_Scene, &r, &args );
		occluded[0] = r.tfar < 0.0f;
	}
	else
	{
		RTCRayQueryContext ctx;
		rtcInitRayQueryContext( &ctx );
		args.context = &ctx;
		args.flags = RTC_RAY_QUERY_FLAG_COHERENT;

		alignas( 16 ) int valid[4];
		RTCRay4 r;
		for ( int i = 0; i < 4; i++ )
		{
			// the lanes past n repeat the first so nothing in them is garbage
			int src = i < n ? i : 0;
			valid[i] = i < n ? -1 : 0;
			r.org_x[i] = s.m_Org[b][0][src]; r.org_y[i] = s.m_Org[b][1][src]; r.org_z[i] = s.m_Org[b][2][src];
			r.dir_x[i] = s.m_Dir[b][0][src]; r.dir_y[i] = s.m_Dir[b][1][src]; r.dir_z[i] = s.m_Dir[b][2][src];
			r.tnear[i] = 0.0f;
			r.tfar[i] = s.m_Len[b][src];
			r.time[i] = 0.0f;
			r.mask[i] = 0xffffffff;
			r.id[i] = i;
			r.flags[i] = 0;
		}

		if ( pCell->m_World.m_Scene )
			Occluded4( pCell->m_World.m_Scene, valid, r, args );
		if ( pCell->m_Sky.m_Scene )
		{
			alignas( 16 ) int open[4];
			int any = 0;
			for ( int i = 0; i < 4; i++ )
			{
				open[i] = ( valid[i] && r.tfar[i] >= 0.0f ) ? -1 : 0;
				any |= open[i];
			}
			if ( any )
				Occluded4( pCell->m_Sky.m_Scene, open, r, args );
		}
		for ( int i = 0; i < n; i++ )
			occluded[i] = r.tfar[i] < 0.0f;
	}

	for ( int i = 0; i < n; i++ )
	{
		RayTracingSingleResult *out = s.m_pOut[b][i];
		out->HitID = occluded[i] ? 0 : -1;
		out->HitDistance = occluded[i] ? 0.0f : 1.0e23f;
		out->ray_length = s.m_Len[b][i];
		out->surface_normal.Init();
	}
}

void Embree_AddToRayStream( EmbreeCell *pCell, EmbreeRayStream &s, const Vector &start, const Vector &end, RayTracingSingleResult *out )
{
	Vector dir = end - start;
	float len = dir.Length();
	if ( !start.IsValid() || !dir.IsValid() || !( len > 0.0f ) || !IsFinite( len ) )
	{
		// nothing to trace, nothing in the way
		out->HitID = -1;
		out->HitDistance = 1.0e23f;
		out->ray_length = len;
		out->surface_normal.Init();
		return;
	}
	dir *= 1.0f / len;

	int b = ( dir.x < 0.0f ? 1 : 0 ) | ( dir.y < 0.0f ? 2 : 0 ) | ( dir.z < 0.0f ? 4 : 0 );
	int n = s.m_nCount[b]++;
	s.m_pOut[b][n] = out;
	for ( int k = 0; k < 3; k++ )
	{
		s.m_Org[b][k][n] = start[k];
		s.m_Dir[b][k][n] = dir[k];
	}
	s.m_Len[b][n] = len;
	if ( n == 3 )
		FlushBucket( pCell, s, b );
}

void Embree_FinishRayStream( EmbreeCell *pCell, EmbreeRayStream &s )
{
	for ( int b = 0; b < 8; b++ )
		FlushBucket( pCell, s, b );
}
