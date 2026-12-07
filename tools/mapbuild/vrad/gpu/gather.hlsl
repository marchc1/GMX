// Light bounced onto points: rays about each point's normal, traced through the scene's BVH, reading the light where
// they land. gmx_gpu.h has the buffers as the C++ side fills them
#include "trace.hlsli"

struct Surface
{
	// lightOffset, width, height, column
	uint4 info;
	// A column's first luxel from the corner of cornerCell, w the units between luxels
	float4 corner;
	int4 cornerCell;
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
	// from the corner of cell
	float4 p;
	int4 cell;
	float4 n;
};

[[vk::binding(2)]] StructuredBuffer<uint4> lookupTriangles;
[[vk::binding(3)]] StructuredBuffer<Surface> surfaces;
[[vk::binding(4)]] StructuredBuffer<LookupVertex> lookupVertices;
[[vk::binding(5)]] StructuredBuffer<float> light;
[[vk::binding(6)]] StructuredBuffer<Sample> samples;
[[vk::binding(7)]] StructuredBuffer<float4> hemisphere;
[[vk::binding(8)]] RWStructuredBuffer<float4> gathered;
// by triangle in tris, its id
[[vk::binding(13)]] StructuredBuffer<uint> triIds;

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
	int3 cell = sample.cell.xyz;
	float3 start = sample.p.xyz + normal * push.nudge;
	float3 sum = float3(0, 0, 0);
	for (uint r = 0; r < push.rays; ++r)
	{
		float3 h = hemisphere[r].xyz;
		float3 direction = tangent * h.x + binormal * h.y + normal * h.z;
		float distance;
		uint hit;
		float2 uv;
		if (!Closest(cell, start, direction, push.maxDistance, distance, hit, uv))
			continue;
		Tri tri = tris[hit];
		uint triangleId = triIds[hit];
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
			float3 landed = float3(cell - surface.cornerCell.xyz) * CellSize + (start - surface.corner.xyz) + direction * distance;
			seen = LightAtLuxel(surface, landed.x / surface.corner.w, landed.y / surface.corner.w);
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
