// The scene's BVH and its triangles, as gmx_gpu.cpp builds them, and rays through it. Triangles count from both sides.
// A ray starts in a cell, at a float from the cell's corner, and meets a triangle in their cells' difference plus
// their floats' difference (gmx_gpu.h)

static const float CellSize = 1024.0;

struct Node
{
	// From the world's origin, grown to take in float error. lo.w: a leaf's first triangle or an inner node's first
	// child (the second follows it); hi.w: a leaf's triangle count, 0 for an inner node
	float4 lo;
	float4 hi;
};

struct Tri
{
	// a from its cell's corner, then the edges to b and c. a.w, e1.w, e2.w: the cell
	float4 a;
	float4 e1;
	float4 e2;
};

[[vk::binding(0)]] StructuredBuffer<Node> nodes;
[[vk::binding(1)]] StructuredBuffer<Tri> tris;

static const uint NoHit = 0xFFFFFFFFu;
// Nodes a ray visits at most. A ray takes hundreds: this only ends one that would hold the GPU past what Windows allows
static const uint MostSteps = 1u << 20;

float3 Inverse(float3 d)
{
	float3 inv;
	inv.x = abs(d.x) > 1e-12 ? 1.0 / d.x : (d.x >= 0.0 ? 1e30 : -1e30);
	inv.y = abs(d.y) > 1e-12 ? 1.0 / d.y : (d.y >= 0.0 ? 1e30 : -1e30);
	inv.z = abs(d.z) > 1e-12 ? 1.0 / d.z : (d.z >= 0.0 ? 1e30 : -1e30);
	return inv;
}

// Where the ray meets a triangle short of tMax, Moller-Trumbore
bool Meets(Tri tri, int3 cell, float3 local, float3 d, float tMax, out float t, out float2 uv)
{
	t = 0.0;
	uv = float2(0, 0);
	float3 p = cross(d, tri.e2.xyz);
	float det = dot(tri.e1.xyz, p);
	if (abs(det) < 1e-12)
		return false;
	float invDet = 1.0 / det;
	int3 triCell = int3(asint(tri.a.w), asint(tri.e1.w), asint(tri.e2.w));
	float3 s = float3(cell - triCell) * CellSize + (local - tri.a.xyz);
	float u = dot(s, p) * invDet;
	if (u < 0.0 || u > 1.0)
		return false;
	float3 q = cross(s, tri.e1.xyz);
	float v = dot(d, q) * invDet;
	if (v < 0.0 || u + v > 1.0)
		return false;
	t = dot(tri.e2.xyz, q) * invDet;
	uv = float2(u, v);
	return t > 0.0 && t < tMax;
}

// The closest triangle a ray hits short of tMax: its index in tris and its barycentrics
bool Closest(int3 cell, float3 local, float3 d, float tMax, out float tHit, out uint hit, out float2 uv)
{
	float3 o = float3(cell) * CellSize + local;
	float3 inv = Inverse(d);
	tHit = tMax;
	hit = NoHit;
	uv = float2(0, 0);
	uint stack[64];
	int depth = 0;
	stack[depth++] = 0;
	uint steps = 0;
	while (depth > 0 && ++steps < MostSteps)
	{
		Node node = nodes[stack[--depth]];
		float3 t0 = (node.lo.xyz - o) * inv;
		float3 t1 = (node.hi.xyz - o) * inv;
		float3 near = min(t0, t1);
		float3 far = max(t0, t1);
		float enter = max(max(near.x, near.y), max(near.z, 0.0));
		float leave = min(min(far.x, far.y), min(far.z, tHit));
		if (enter > leave)
			continue;
		uint first = asuint(node.lo.w);
		uint count = asuint(node.hi.w);
		if (count == 0)
		{
			if (depth < 62)
			{
				stack[depth++] = first + 1;
				stack[depth++] = first;
			}
			continue;
		}
		for (uint i = first; i < first + count; ++i)
		{
			float t;
			float2 bary;
			if (Meets(tris[i], cell, local, d, tHit, t, bary))
			{
				tHit = t;
				hit = i;
				uv = bary;
			}
		}
	}
	return hit != NoHit;
}

// Whether a ray hits anything short of tMax
bool Occluded(int3 cell, float3 local, float3 d, float tMax)
{
	float3 o = float3(cell) * CellSize + local;
	float3 inv = Inverse(d);
	uint stack[64];
	int depth = 0;
	stack[depth++] = 0;
	uint steps = 0;
	while (depth > 0 && ++steps < MostSteps)
	{
		Node node = nodes[stack[--depth]];
		float3 t0 = (node.lo.xyz - o) * inv;
		float3 t1 = (node.hi.xyz - o) * inv;
		float3 near = min(t0, t1);
		float3 far = max(t0, t1);
		float enter = max(max(near.x, near.y), max(near.z, 0.0));
		float leave = min(min(far.x, far.y), min(far.z, tMax));
		if (enter > leave)
			continue;
		uint first = asuint(node.lo.w);
		uint count = asuint(node.hi.w);
		if (count == 0)
		{
			if (depth < 62)
			{
				stack[depth++] = first + 1;
				stack[depth++] = first;
			}
			continue;
		}
		for (uint i = first; i < first + count; ++i)
		{
			float t;
			float2 bary;
			if (Meets(tris[i], cell, local, d, tMax, t, bary))
				return true;
		}
	}
	return false;
}
