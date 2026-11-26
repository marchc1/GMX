#include "vrad.h"
#include "trace_embree.h"
#include <embree4/rtcore.h>

struct EmbreeCell
{
	RTCScene m_Scene;
	RayTracingEnvironment *m_pEnv;
	// per triangle: the env's id (TRACE_ID_*) and flags
	CUtlVector<int32> m_TriangleIDs;
	CUtlVector<uint8> m_Flags;
};

static RTCDevice s_Device = NULL;

static void EmbreeError( void *, RTCError code, const char *str )
{
	Error( "Embree error %d: %s\n", (int)code, str ? str : "" );
}

// builds run on one thread, so the BVHs come out the same every run
static RTCDevice Device()
{
	if ( !s_Device )
	{
		s_Device = rtcNewDevice( "threads=1" );
		if ( !s_Device )
			Error( "Embree: rtcNewDevice failed (%d)\n", (int)rtcGetDeviceError( NULL ) );
		rtcSetDeviceErrorFunction( s_Device, EmbreeError, NULL );
	}
	return s_Device;
}

bool Embree_Available()
{
	return true;
}

EmbreeCell *Embree_BuildCell( RayTracingEnvironment *pEnv )
{
	EmbreeCell *pCell = new EmbreeCell;
	pCell->m_pEnv = pEnv;
	pCell->m_Scene = rtcNewScene( Device() );
	rtcSetSceneFlags( pCell->m_Scene, RTC_SCENE_FLAG_FILTER_FUNCTION_IN_ARGUMENTS );
	rtcSetSceneBuildQuality( pCell->m_Scene, RTC_BUILD_QUALITY_HIGH );

	int n = pEnv->OptimizedTriangleList.Count();
	pCell->m_TriangleIDs.SetCount( n );
	pCell->m_Flags.SetCount( n );
	if ( n )
	{
		RTCGeometry geom = rtcNewGeometry( Device(), RTC_GEOMETRY_TYPE_TRIANGLE );
		float *pVerts = (float *)rtcSetNewGeometryBuffer( geom, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT3, 3 * sizeof( float ), 3 * n );
		unsigned *pIndices = (unsigned *)rtcSetNewGeometryBuffer( geom, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3, 3 * sizeof( unsigned ), n );
		for ( int t = 0; t < n; t++ )
		{
			CacheOptimizedTriangle &tri = pEnv->OptimizedTriangleList[t];
			for ( int k = 0; k < 3; k++ )
			{
				const Vector &v = tri.Vertex( k );
				pVerts[9 * t + 3 * k + 0] = v.x;
				pVerts[9 * t + 3 * k + 1] = v.y;
				pVerts[9 * t + 3 * k + 2] = v.z;
				pIndices[3 * t + k] = 3 * t + k;
			}
			pCell->m_TriangleIDs[t] = tri.m_Data.m_GeometryData.m_nTriangleID;
			pCell->m_Flags[t] = tri.m_Data.m_GeometryData.m_nFlags;
		}
		rtcSetGeometryEnableFilterFunctionFromArguments( geom, true );
		rtcSetGeometryBuildQuality( geom, RTC_BUILD_QUALITY_HIGH );
		rtcCommitGeometry( geom );
		rtcAttachGeometry( pCell->m_Scene, geom );
		rtcReleaseGeometry( geom );
	}
	rtcCommitScene( pCell->m_Scene );
	return pCell;
}

void Embree_FreeCell( EmbreeCell *pCell )
{
	if ( !pCell )
		return;
	rtcReleaseScene( pCell->m_Scene );
	delete pCell;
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

	// skips the skip id, and lets the callback see transparent triangles one lane at a time.
	// The ray's id is its lane in the FourRays
	void Filter( const RTCFilterFunctionNArguments *args )
	{
		FilterContext *pCtx = (FilterContext *)args->context;
		for ( unsigned i = 0; i < args->N; i++ )
		{
			if ( args->valid[i] != -1 )
				continue;
			unsigned prim = RTCHitN_primID( args->hit, args->N, i );
			if ( pCtx->m_pCell->m_TriangleIDs[prim] == pCtx->m_nSkip )
			{
				args->valid[i] = 0;
				continue;
			}
			if ( !pCtx->m_pCallback || !( pCtx->m_pCell->m_Flags[prim] & FCACHETRI_TRANSPARENT ) )
				continue;

			unsigned lane = RTCRayN_id( args->ray, args->N, i );
			float u = RTCHitN_u( args->hit, args->N, i );
			float v = RTCHitN_v( args->hit, args->N, i );
			uint32 mask[4] = { 0, 0, 0, 0 };
			mask[lane & 3] = 0xffffffff;
			fltx4 hitMask = LoadUnalignedSIMD( (float *)mask );
			// weights of the triangle's vertices 0, 1, 2, as the KD tracer passes them
			fltx4 b0 = ReplicateX4( 1.0f - u - v ), b1 = ReplicateX4( u ), b2 = ReplicateX4( v );
			const TriIntersectData_t &tri = pCtx->m_pCell->m_pEnv->OptimizedTriangleList[prim].m_Data.m_IntersectData;
			if ( pCtx->m_pCallback->VisitTriangle_ShouldContinue( tri, *pCtx->m_pRays, &hitMask, &b0, &b1, &b2, prim ) )
				args->valid[i] = 0;
		}
	}

	bool LaneValid( const FourRays &rays, fltx4 TMin, fltx4 TMax, int i )
	{
		float tn = SubFloat( TMin, i ), tf = SubFloat( TMax, i );
		if ( !( tn <= tf ) )
			return false;
		Vector o = rays.origin.Vec( i ), d = rays.direction.Vec( i );
		return o.IsValid() && d.IsValid() && IsFinite( tf );
	}

	void SetRay( RTCRay &r, const FourRays &rays, fltx4 TMin, fltx4 TMax, int i )
	{
		Vector o = rays.origin.Vec( i ), d = rays.direction.Vec( i );
		r.org_x = o.x; r.org_y = o.y; r.org_z = o.z;
		r.dir_x = d.x; r.dir_y = d.y; r.dir_z = d.z;
		r.tnear = SubFloat( TMin, i );
		r.tfar = SubFloat( TMax, i );
		r.time = 0.0f;
		r.mask = 0xffffffff;
		r.id = i;
		r.flags = 0;
	}

	void SetRay4( RTCRay4 &r, const FourRays &rays, fltx4 TMin, fltx4 TMax, int i )
	{
		Vector o = rays.origin.Vec( i ), d = rays.direction.Vec( i );
		r.org_x[i] = o.x; r.org_y[i] = o.y; r.org_z[i] = o.z;
		r.dir_x[i] = d.x; r.dir_y[i] = d.y; r.dir_z[i] = d.z;
		r.tnear[i] = SubFloat( TMin, i );
		r.tfar[i] = SubFloat( TMax, i );
		r.time[i] = 0.0f;
		r.mask[i] = 0xffffffff;
		r.id[i] = i;
		r.flags[i] = 0;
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

	FilterContext ctx;
	rtcInitRayQueryContext( &ctx.m_Context );
	ctx.m_pCell = pCell;
	ctx.m_nSkip = skip_id;
	ctx.m_pCallback = pCallback;
	ctx.m_pRays = &rays;
	bool bFilter = skip_id != -1 || pCallback;

	int valid[4];
	for ( int i = 0; i < 4; i++ )
		valid[i] = LaneValid( rays, TMin, TMax, i ) ? -1 : 0;

	auto &tris = pCell->m_pEnv->OptimizedTriangleList;
	auto hit = [&]( int i, unsigned prim, float t )
	{
		out->HitIds[i] = (int32)prim;
		dist[i] = t;
		const TriIntersectData_t &tri = tris[prim].m_Data.m_IntersectData;
		normal[i].Init( tri.m_flNx, tri.m_flNy, tri.m_flNz );
	};

	if ( bAnyHit )
	{
		RTCOccludedArguments args;
		rtcInitOccludedArguments( &args );
		args.context = &ctx.m_Context;
		args.filter = bFilter ? Filter : NULL;
		if ( g_bEmbreeSingle )
		{
			for ( int i = 0; i < 4; i++ )
			{
				if ( !valid[i] )
					continue;
				RTCRay r;
				SetRay( r, rays, TMin, TMax, i );
				rtcOccluded1( pCell->m_Scene, &r, &args );
				if ( r.tfar < 0.0f )
				{
					out->HitIds[i] = 0;
					dist[i] = 0.0f;
				}
			}
		}
		else if ( valid[0] | valid[1] | valid[2] | valid[3] )
		{
			RTCRay4 r;
			for ( int i = 0; i < 4; i++ )
				SetRay4( r, rays, TMin, TMax, i );
			rtcOccluded4( valid, pCell->m_Scene, &r, &args );
			for ( int i = 0; i < 4; i++ )
			{
				if ( valid[i] && r.tfar[i] < 0.0f )
				{
					out->HitIds[i] = 0;
					dist[i] = 0.0f;
				}
			}
		}
	}
	else
	{
		RTCIntersectArguments args;
		rtcInitIntersectArguments( &args );
		args.context = &ctx.m_Context;
		args.filter = bFilter ? Filter : NULL;
		if ( g_bEmbreeSingle )
		{
			for ( int i = 0; i < 4; i++ )
			{
				if ( !valid[i] )
					continue;
				RTCRayHit rh;
				SetRay( rh.ray, rays, TMin, TMax, i );
				rh.hit.geomID = RTC_INVALID_GEOMETRY_ID;
				rh.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
				rtcIntersect1( pCell->m_Scene, &rh, &args );
				if ( rh.hit.geomID != RTC_INVALID_GEOMETRY_ID )
					hit( i, rh.hit.primID, rh.ray.tfar );
			}
		}
		else if ( valid[0] | valid[1] | valid[2] | valid[3] )
		{
			RTCRayHit4 rh;
			for ( int i = 0; i < 4; i++ )
			{
				SetRay4( rh.ray, rays, TMin, TMax, i );
				rh.hit.geomID[i] = RTC_INVALID_GEOMETRY_ID;
				rh.hit.instID[0][i] = RTC_INVALID_GEOMETRY_ID;
			}
			rtcIntersect4( valid, pCell->m_Scene, &rh, &args );
			for ( int i = 0; i < 4; i++ )
			{
				if ( valid[i] && rh.hit.geomID[i] != RTC_INVALID_GEOMETRY_ID )
					hit( i, rh.hit.primID[i], rh.ray.tfar[i] );
			}
		}
	}

	out->HitDistance = LoadUnalignedSIMD( dist );
	out->surface_normal.LoadAndSwizzle( normal[0], normal[1], normal[2], normal[3] );
}
