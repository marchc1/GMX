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

// units. Way over a float ulp anywhere in a cell
#define EMBREE_MARGIN ( 1.0f / 32.0f )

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
			Vector c = ( tri.Vertex( 0 ) + tri.Vertex( 1 ) + tri.Vertex( 2 ) ) * ( 1.0f / 3.0f );
			for ( int k = 0; k < 3; k++ )
			{
				// Embree only finds candidates, KDTest decides. Grown a bit so hits on or near
				// the edges reach it too
				Vector v = tri.Vertex( k ), out = v - c;
				float l = out.Length();
				if ( l > 0.0f )
					v += out * ( ( l * 1.0e-4f + EMBREE_MARGIN ) / l );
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
		fltx4 m_TMax;
		bool m_bAnyHit;
	};

	struct KDHit
	{
		fltx4 m_Hit, m_T, m_B0, m_B1, m_B2;
	};

	// the KD tracer's triangle test (raytrace.cpp), same ops in the same order, all four lanes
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

	bool LaneSet( const fltx4 &mask, int lane )
	{
		return ( TestSignSIMD( mask ) >> lane ) & 1;
	}

	// Embree's hits are only candidates, KDTest has the last word.
	// The callback sees transparent triangles one lane at a time. The ray's id is its lane in the FourRays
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

			unsigned lane = RTCRayN_id( args->ray, args->N, i ) & 3;
			const TriIntersectData_t &tri = pCtx->m_pCell->m_pEnv->OptimizedTriangleList[prim].m_Data.m_IntersectData;
			KDHit kd;
			KDTest( tri, *pCtx->m_pRays, kd );
			if ( !LaneSet( kd.m_Hit, lane ) || ( pCtx->m_bAnyHit && !( SubFloat( kd.m_T, lane ) < SubFloat( pCtx->m_TMax, lane ) ) ) )
			{
				args->valid[i] = 0;
				continue;
			}

			if ( !pCtx->m_pCallback || !( pCtx->m_pCell->m_Flags[prim] & FCACHETRI_TRANSPARENT ) )
				continue;
			uint32 mask[4] = { 0, 0, 0, 0 };
			mask[lane] = 0xffffffff;
			fltx4 hitMask = LoadUnalignedSIMD( (float *)mask );
			// the KD tracer's order
			if ( pCtx->m_pCallback->VisitTriangle_ShouldContinue( tri, *pCtx->m_pRays, &hitMask, &kd.m_B1, &kd.m_B2, &kd.m_B0, prim ) )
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

	// started a bit behind and ended a bit past, the filter has the real bounds
	void CandidateRay( const FourRays &rays, fltx4 TMax, int i, Vector &o, Vector &d, float &tfar )
	{
		o = rays.origin.Vec( i );
		d = rays.direction.Vec( i );
		o -= d * ( 2.0f * EMBREE_MARGIN );
		float t = SubFloat( TMax, i );
		tfar = t + t * 1.0e-5f + 4.0f * EMBREE_MARGIN;
	}

	void SetRay( RTCRay &r, const FourRays &rays, fltx4 TMax, int i )
	{
		Vector o, d;
		float tfar;
		CandidateRay( rays, TMax, i, o, d, tfar );
		r.org_x = o.x; r.org_y = o.y; r.org_z = o.z;
		r.dir_x = d.x; r.dir_y = d.y; r.dir_z = d.z;
		r.tnear = 0.0f;
		r.tfar = tfar;
		r.time = 0.0f;
		r.mask = 0xffffffff;
		r.id = i;
		r.flags = 0;
	}

	void SetRay4( RTCRay4 &r, const FourRays &rays, fltx4 TMax, int i )
	{
		Vector o, d;
		float tfar;
		CandidateRay( rays, TMax, i, o, d, tfar );
		r.org_x[i] = o.x; r.org_y[i] = o.y; r.org_z[i] = o.z;
		r.dir_x[i] = d.x; r.dir_y[i] = d.y; r.dir_z[i] = d.z;
		r.tnear[i] = 0.0f;
		r.tfar[i] = tfar;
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
	ctx.m_TMax = TMax;
	ctx.m_bAnyHit = bAnyHit;

	int valid[4];
	for ( int i = 0; i < 4; i++ )
		valid[i] = LaneValid( rays, TMin, TMax, i ) ? -1 : 0;
	if ( !( valid[0] | valid[1] | valid[2] | valid[3] ) )
	{
		out->HitDistance = LoadUnalignedSIMD( dist );
		out->surface_normal.LoadAndSwizzle( normal[0], normal[1], normal[2], normal[3] );
		return;
	}

	// the distance is the KD tracer's
	auto &tris = pCell->m_pEnv->OptimizedTriangleList;
	auto hit = [&]( int i, unsigned prim )
	{
		const TriIntersectData_t &tri = tris[prim].m_Data.m_IntersectData;
		KDHit kd;
		KDTest( tri, rays, kd );
		out->HitIds[i] = (int32)prim;
		dist[i] = SubFloat( kd.m_T, i );
		normal[i].Init( tri.m_flNx, tri.m_flNy, tri.m_flNz );
	};

	if ( bAnyHit )
	{
		RTCOccludedArguments args;
		rtcInitOccludedArguments( &args );
		args.context = &ctx.m_Context;
		args.filter = Filter;
		if ( g_bEmbreeSingle )
		{
			for ( int i = 0; i < 4; i++ )
			{
				if ( !valid[i] )
					continue;
				RTCRay r;
				SetRay( r, rays, TMax, i );
				rtcOccluded1( pCell->m_Scene, &r, &args );
				if ( r.tfar < 0.0f )
				{
					out->HitIds[i] = 0;
					dist[i] = 0.0f;
				}
			}
		}
		else
		{
			RTCRay4 r;
			for ( int i = 0; i < 4; i++ )
				SetRay4( r, rays, TMax, i );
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
		args.filter = Filter;
		if ( g_bEmbreeSingle )
		{
			for ( int i = 0; i < 4; i++ )
			{
				if ( !valid[i] )
					continue;
				RTCRayHit rh;
				SetRay( rh.ray, rays, TMax, i );
				rh.hit.geomID = RTC_INVALID_GEOMETRY_ID;
				rh.hit.instID[0] = RTC_INVALID_GEOMETRY_ID;
				rtcIntersect1( pCell->m_Scene, &rh, &args );
				if ( rh.hit.geomID != RTC_INVALID_GEOMETRY_ID )
					hit( i, rh.hit.primID );
			}
		}
		else
		{
			RTCRayHit4 rh;
			for ( int i = 0; i < 4; i++ )
			{
				SetRay4( rh.ray, rays, TMax, i );
				rh.hit.geomID[i] = RTC_INVALID_GEOMETRY_ID;
				rh.hit.instID[0][i] = RTC_INVALID_GEOMETRY_ID;
			}
			rtcIntersect4( valid, pCell->m_Scene, &rh, &args );
			for ( int i = 0; i < 4; i++ )
			{
				if ( valid[i] && rh.hit.geomID[i] != RTC_INVALID_GEOMETRY_ID )
					hit( i, rh.hit.primID[i] );
			}
		}
	}

	out->HitDistance = LoadUnalignedSIMD( dist );
	out->surface_normal.LoadAndSwizzle( normal[0], normal[1], normal[2], normal[3] );
}
