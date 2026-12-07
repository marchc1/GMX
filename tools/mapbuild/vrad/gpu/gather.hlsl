// Light bounced onto points: rays about each point's normal, traced through the scene's BVH, reading the light where
// they land. gmx_gpu.h has the buffers as the C++ side fills them

struct Node
{
	// lo.w: a leaf's first triangle or an inner node's first child (the second follows it); hi.w: a leaf's triangle
	// count, 0 for an inner node
	float4 lo;
	float4 hi;
};

struct Tri
{
	// a.w: the triangle's id
	float4 a;
	float4 e1;
	float4 e2;
};

struct Surface
{
	// lightOffset, width, height, column
	uint4 info;
	// xyz the corner, w the units between luxels
	float4 corner;
	float4 reflectivity;
};

struct LookupVertex
{
	// xy
	float4 luxel;
	// xyz
	float4 normal;
};

struct Sample
{
	float4 p;
	float4 n;
};

[[vk::binding(0)]] StructuredBuffer<Node> nodes;
[[vk::binding(1)]] StructuredBuffer<Tri> tris;
[[vk::binding(2)]] StructuredBuffer<uint4> lookupTriangles;
[[vk::binding(3)]] StructuredBuffer<Surface> surfaces;
[[vk::binding(4)]] StructuredBuffer<LookupVertex> lookupVertices;
[[vk::binding(5)]] StructuredBuffer<float> light;
[[vk::binding(6)]] StructuredBuffer<Sample> samples;
[[vk::binding(7)]] StructuredBuffer<float4> hemisphere;
[[vk::binding(8)]] RWStructuredBuffer<float4> gathered;

struct Push
{
	uint first;
	uint count;
	uint rays;
	uint lookupCount;
	float nudge;
	float maxDistance;
};

[[vk::push_constant]] Push push;

static const uint NoHit = 0xFFFFFFFFu;

// The closest triangle a ray hits short of tMax, both sides counting: its index in tris and its barycentrics
bool Closest(float3 o, float3 d, float tMax, out float tHit, out uint hit, out float2 uv)
{
	float3 inv;
	inv.x = abs(d.x) > 1e-12 ? 1.0 / d.x : (d.x >= 0.0 ? 1e30 : -1e30);
	inv.y = abs(d.y) > 1e-12 ? 1.0 / d.y : (d.y >= 0.0 ? 1e30 : -1e30);
	inv.z = abs(d.z) > 1e-12 ? 1.0 / d.z : (d.z >= 0.0 ? 1e30 : -1e30);
	tHit = tMax;
	hit = NoHit;
	uv = float2(0, 0);
	uint stack[64];
	int depth = 0;
	stack[depth++] = 0;
	while (depth > 0)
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
			Tri tri = tris[i];
			float3 p = cross(d, tri.e2.xyz);
			float det = dot(tri.e1.xyz, p);
			if (abs(det) < 1e-12)
				continue;
			float invDet = 1.0 / det;
			float3 s = o - tri.a.xyz;
			float u = dot(s, p) * invDet;
			if (u < 0.0 || u > 1.0)
				continue;
			float3 q = cross(s, tri.e1.xyz);
			float v = dot(d, q) * invDet;
			if (v < 0.0 || u + v > 1.0)
				continue;
			float t = dot(tri.e2.xyz, q) * invDet;
			if (t > 0.0 && t < tHit)
			{
				tHit = t;
				hit = i;
				uv = float2(u, v);
			}
		}
	}
	return hit != NoHit;
}

// Bilinear over a surface's luxels, leaving out uncovered ones. u and v in luxels, centres at integers
float3 LightAtLuxel(Surface surface, float u, float v)
{
	int width = (int)surface.info.y;
	int height = (int)surface.info.z;
	u = clamp(u, 0.0, width - 1.0);
	v = clamp(v, 0.0, height - 1.0);
	int i = max(min((int)u, width - 2), 0);
	int j = max(min((int)v, height - 2), 0);
	float fu = u - i;
	float fv = v - j;
	float3 sum = float3(0, 0, 0);
	float weight = 0.0;
	for (int k = 0; k < 4; ++k)
	{
		int x = min(i + (k & 1), width - 1);
		int y = min(j + (k >> 1), height - 1);
		uint at = (surface.info.x + (uint)(y * width + x)) * 3;
		if (light[at] < 0.0)
			continue;
		float w = ((k & 1) ? fu : 1.0 - fu) * ((k >> 1) ? fv : 1.0 - fv);
		sum += float3(light[at], light[at + 1], light[at + 2]) * w;
		weight += w;
	}
	return weight > 0.0 ? sum / weight : sum;
}

// VectorVectors: two directions across a normal
void Across(float3 forward, out float3 right, out float3 up)
{
	if (forward.x == 0.0 && forward.y == 0.0)
	{
		right = float3(1, 0, 0);
		up = float3(-forward.z, 0, 0);
		return;
	}
	right = normalize(cross(forward, float3(0, 0, 1)));
	up = normalize(cross(right, forward));
}

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= push.count)
		return;
	uint index = push.first + id.x;
	Sample sample = samples[index];
	float3 normal = sample.n.xyz;
	float3 tangent, binormal;
	Across(normal, tangent, binormal);
	float3 start = sample.p.xyz + normal * push.nudge;
	float3 sum = float3(0, 0, 0);
	for (uint r = 0; r < push.rays; ++r)
	{
		float3 h = hemisphere[r].xyz;
		float3 direction = tangent * h.x + binormal * h.y + normal * h.z;
		float distance;
		uint hit;
		float2 uv;
		if (!Closest(start, direction, push.maxDistance, distance, hit, uv))
			continue;
		Tri tri = tris[hit];
		uint triangleId = asuint(tri.a.w);
		if (triangleId >= push.lookupCount)
			continue;
		uint4 lookup = lookupTriangles[triangleId];
		if (lookup.x == NoHit)
			continue;
		Surface surface = surfaces[lookup.x];
		float3 seen;
		float3 facing;
		if (surface.info.w != 0)
		{
			float3 landed = start + direction * distance;
			seen = LightAtLuxel(surface, (landed.x - surface.corner.x) / surface.corner.w, (landed.y - surface.corner.y) / surface.corner.w);
			facing = normalize(cross(tri.e1.xyz, tri.e2.xyz));
			if (facing.z < 0.0)
				facing = -facing;
		}
		else
		{
			LookupVertex a = lookupVertices[lookup.y];
			LookupVertex b = lookupVertices[lookup.z];
			LookupVertex c = lookupVertices[lookup.w];
			float w0 = 1.0 - uv.x - uv.y;
			float2 luxel = a.luxel.xy * w0 + b.luxel.xy * uv.x + c.luxel.xy * uv.y - 0.5;
			seen = LightAtLuxel(surface, luxel.x, luxel.y);
			facing = normalize(a.normal.xyz * w0 + b.normal.xyz * uv.x + c.normal.xyz * uv.y);
		}
		if (dot(facing, direction) > 0.0)
			continue;
		sum += seen * surface.reflectivity.xyz;
	}
	gathered[index] = float4(sum / push.rays, 0.0);
}
