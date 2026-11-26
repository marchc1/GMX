// BSP tree queries in a frame (frames.h): points, boxes and rays are in frame coordinates, plane dists get
// moved into the frame. In cell 0 with no offset it's the stock code, plane dists and all.
#pragma once

#include "frames.h"
#include "bsplib.h"
#include "bsptreedata.h"

class CFrameBSPTree : public ISpatialQuery
{
public:
	CFrameBSPTree() { SetFrame( DVector( 0, 0, 0 ) ); }
	explicit CFrameBSPTree( const DVector &frame ) { SetFrame( frame ); }

	void SetFrame( const DVector &frame );
	const DVector &Frame() const { return m_Frame; }
	float PlaneDist( int planenum ) const;

	int LeafCount() const;
	bool EnumerateLeavesAtPoint( Vector const& pt, ISpatialLeafEnumerator* pEnum, intp context );
	bool EnumerateLeavesInBox( Vector const& mins, Vector const& maxs, ISpatialLeafEnumerator* pEnum, intp context );
	bool EnumerateLeavesInSphere( Vector const& center, float radius, ISpatialLeafEnumerator* pEnum, intp context );
	bool EnumerateLeavesAlongRay( Ray_t const& ray, ISpatialLeafEnumerator* pEnum, intp context );

	// bsplib's EnumerateNodesAlongRay
	bool EnumerateNodesAlongRay( Ray_t const& ray, IBSPNodeEnumerator* pEnum, intp context );

private:
	bool EnumerateLeavesInBox_R( int node, Vector const& mins, Vector const& maxs, ISpatialLeafEnumerator* pEnum, intp context );
	bool EnumerateLeavesInSphere_R( int node, Vector const& origin, float radius, ISpatialLeafEnumerator* pEnum, intp context );
	bool EnumerateLeavesAlongRay_R( int node, Ray_t const& ray, Vector const& start, Vector const& end, ISpatialLeafEnumerator* pEnum, intp context );
	bool EnumerateNodesAlongRay_R( int node, Ray_t const& ray, float start, float end, IBSPNodeEnumerator* pEnum, intp context );

	DVector m_Frame;
	bool m_bLocal;
};
