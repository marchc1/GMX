// -embree: Intel Embree 4 traces the rays instead of the KD trees. One Embree scene per frame cell, built from
// the same cell-local float triangles as the cell's KD scene, so hit ids are the same triangle indices.
// Embree only finds candidates, the KD tracer's own triangle test decides what's a hit
#pragma once

#include "raytrace.h"

// g_bEmbree is -embree. g_bEmbreeSingle is -embree1: one rtcIntersect1/rtcOccluded1 per ray instead of the
// 4-wide calls

struct EmbreeCell;

// call before pEnv->SetupAccelerationStructure(), while the env still has its triangle vertices
EmbreeCell *Embree_BuildCell( RayTracingEnvironment *pEnv );
void Embree_FreeCell( EmbreeCell *pCell );

// RayTracingEnvironment::Trace4Rays, from Embree. With bAnyHit a lane only says whether something is hit
// before TMax (HitIds 0, HitDistance 0). pCallback sees each candidate hit on a transparent triangle.
void Embree_Trace4Rays( EmbreeCell *pCell, const FourRays &rays, fltx4 TMin, fltx4 TMax, RayTracingResult *out,
	int32 skip_id, ITransparentTriangleCallback *pCallback, bool bAnyHit );

bool Embree_Available();
