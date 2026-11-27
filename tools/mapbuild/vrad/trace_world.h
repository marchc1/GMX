// The ray tracing scene, split into one float scene per frame cell (frames.h).
// A triangle goes into every cell its bounds touch, in that cell's coordinates. A ray is traced in the
// cells it passes through and the closest hit wins, so occluders shadow across cell edges.
#pragma once

#include "raytrace.h"
#include "frames.h"

struct EmbreeCell;
struct EmbreeRayStream;

struct TraceWorldResult
{
	RayTracingResult m_Result;
	RayTracingEnvironment *m_pEnv[4];	// the scene each hit is in
};

class CTraceWorld
{
public:
	~CTraceWorld();

	void AddTriangle( int32 id, const DVector &v0, const DVector &v1, const DVector &v2, const Vector &color );
	void AddTriangle( int32 id, const DVector &v0, const DVector &v1, const DVector &v2, const Vector &color, uint16 flags, int32 materialIndex );
	void AddAxisAlignedRectangularSolid( int32 id, const DVector &mins, const DVector &maxs, const Vector &color );
	void SetupAccelerationStructure();

	// rays are in frame coordinates. With bAnyHit a lane only needs to know if something is hit before TMax
	// (-embree answers it with occlusion queries, then HitIds is 0 and HitDistance 0)
	void Trace4Rays( const DVector &frame, const FourRays &rays, fltx4 TMin, fltx4 TMax, TraceWorldResult *out,
		int32 skip_id = -1, ITransparentTriangleCallback *pCallback = NULL, bool bAnyHit = false );
	void TraceSingleRay( const DVector &frame, const Vector &start, const Vector &end, RayTracingSingleResult *out, bool bAnyHit = false );

	// -embree, rays in the only cell's own frame: per lane 1.0 if the first thing the ray hits before TMax isn't sky.
	// Returns false, and does nothing, in any other case. Then Trace4Rays has to do it
	bool TraceSkyOcclusion( const DVector &frame, const FourRays &rays, fltx4 TMin, fltx4 TMax, fltx4 *pOcclusion,
		int32 skip_id, ITransparentTriangleCallback *pCallback );

	// vismat's rays, -embree: whether anything is between start and end. Whether this takes the rays, or they go
	// through TraceSingleRay / the cell env's own ray stream, depends on the frame
	bool UsesEmbreeStream( const DVector &frame ) const;
	void AddToEmbreeStream( EmbreeRayStream &s, const Vector &start, const Vector &end, RayTracingSingleResult *out );
	void FinishEmbreeStream( EmbreeRayStream &s );

	int CellCount() const { return m_Cells.Count(); }
	RayTracingEnvironment *CellEnv( int i ) { return m_Cells[i].m_pEnv; }
	const DVector &CellOrigin( int i ) const { return m_Cells[i].m_Origin; }

	// the scene the current ray is being traced in, for the transparency callbacks
	static RayTracingEnvironment *CurrentEnv();

private:
	struct Cell
	{
		int m_Key[3];
		DVector m_Origin;
		RayTracingEnvironment *m_pEnv;
		// per triangle in m_pEnv: the same number in every cell the triangle went into
		CUtlVector<int32> m_WorldTriIds;
		EmbreeCell *m_pEmbree = NULL;
	};

	void TraceCell( Cell &cell, const FourRays &rays, fltx4 TMin, fltx4 TMax, RayTracingResult *out,
		int32 skip_id, ITransparentTriangleCallback *pCallback, bool bAnyHit );
	void Trace4RaysCounted( const DVector &frame, const FourRays &rays, fltx4 TMin, fltx4 TMax, TraceWorldResult *out,
		int32 skip_id, ITransparentTriangleCallback *pCallback, bool bAnyHit );

	int FindOrAddCell( int x, int y, int z );
	void CellRange( const DVector &mins, const DVector &maxs, int lo[3], int hi[3] );

	CUtlVector<Cell> m_Cells;
	int32 m_nWorldTris = 0;
};

extern CTraceWorld g_TraceWorld;

// -embree, and -embree1 for one rtcIntersect1/rtcOccluded1 per ray instead of the 4-wide calls (trace_embree.h).
// With -embree the cells have no KD tree
extern bool g_bEmbree;
extern bool g_bEmbreeSingle;
