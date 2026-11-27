// -embree: Intel Embree 4 traces the rays instead of the KD trees. One pair of Embree scenes per frame cell,
// built from the same cell-local float triangles as the cell's env, so hit ids are the same triangle indices.
//
// Each cell has a world scene and a sky scene (sky faces only). Triangles nothing has to look at, the plain
// opaque ones, go into a geometry with no filter function, so Embree never leaves its fast path for them.
// Static props and transparent triangles go into a second geometry with a filter function, which only runs
// when a query has a skip id or a transparency callback.
// Embree's own triangle test decides the hits, so edge cases can differ from the KD tracer's by a float ulp.
#pragma once

#include "raytrace.h"

struct EmbreeCell;

// vismat's rays: collected into one bucket per direction octant and traced four at a time
struct EmbreeRayStream
{
	EmbreeRayStream() { memset( m_nCount, 0, sizeof( m_nCount ) ); }

	int m_nCount[8];
	RayTracingSingleResult *m_pOut[8][4];
	float m_Org[8][3][4];
	float m_Dir[8][3][4];
	float m_Len[8][4];
};

// call before pEnv->SetupAccelerationStructure() / Embree_FinishEnv(), while the env still has its triangle vertices
EmbreeCell *Embree_BuildCell( RayTracingEnvironment *pEnv );
void Embree_FreeCell( EmbreeCell *pCell );

// What the KD setup does besides the tree: the env's bounds and the triangles in intersection format.
// -embree skips the tree, nothing reads it
void Embree_FinishEnv( RayTracingEnvironment *pEnv );

// RayTracingEnvironment::Trace4Rays, from Embree. With bAnyHit a lane only says whether something is hit
// before TMax (HitIds 0, HitDistance 0). pCallback sees each candidate hit on a transparent triangle.
void Embree_Trace4Rays( EmbreeCell *pCell, const FourRays &rays, fltx4 TMin, fltx4 TMax, RayTracingResult *out,
	int32 skip_id, ITransparentTriangleCallback *pCallback, bool bAnyHit );

// Per lane 1.0 if the first thing the ray hits before TMax is not sky, else 0.0. Closest hit in the sky scene,
// then any hit in the world scene up to that distance, instead of the closest hit in everything
void Embree_TraceSky( EmbreeCell *pCell, const FourRays &rays, fltx4 TMin, fltx4 TMax, fltx4 *pOcclusion,
	int32 skip_id, ITransparentTriangleCallback *pCallback );

// vismat: is anything between start and end. The result is HitID -1 for visible, else 0 (HitDistance 0).
// It is filled in by Embree_FinishRayStream at the latest
void Embree_AddToRayStream( EmbreeCell *pCell, EmbreeRayStream &s, const Vector &start, const Vector &end, RayTracingSingleResult *out );
void Embree_FinishRayStream( EmbreeCell *pCell, EmbreeRayStream &s );
