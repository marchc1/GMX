// What rays read where they land: the light on the surfaces, as gmx_gpu.h's SetScene and SetLight fill it
#include "trace.hlsli"

struct Surface
{
	// slotOffset, width, height, column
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

[[vk::binding(2)]] StructuredBuffer<uint4> lookupTriangles;
[[vk::binding(3)]] StructuredBuffer<Surface> surfaces;
[[vk::binding(4)]] StructuredBuffer<LookupVertex> lookupVertices;
[[vk::binding(5)]] StructuredBuffer<float> light;
// by triangle in tris, its id
[[vk::binding(13)]] StructuredBuffer<uint> triIds;
// by each surface's luxel, its place in light, or 0xFFFFFFFF where nothing covers it
[[vk::binding(16)]] StructuredBuffer<uint> slots;

// Bilinear over a surface's luxels, leaving out uncovered ones. u and v in luxels, centres at integers
float3 LightAtLuxel(Surface surface, float u, float v)
{
	int width = (int)surface.info.y;
	int height = (int)surface.info.z;
	uint luxels, slotCount, stride;
	light.GetDimensions(luxels, stride);
	slots.GetDimensions(slotCount, stride);
	if (width < 1 || height < 1)
		return float3(0, 0, 0);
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
		uint slot = surface.info.x + (uint)(y * width + x);
		if (slot >= slotCount || slots[slot] == 0xFFFFFFFFu)
			continue;
		uint at = slots[slot] * 3;
		if (at + 2 >= luxels)
			continue;
		float w = ((k & 1) ? fu : 1.0 - fu) * ((k >> 1) ? fv : 1.0 - fv);
		sum += float3(light[at], light[at + 1], light[at + 2]) * w;
		weight += w;
	}
	return weight > 0.0 ? sum / weight : sum;
}

// The light a ray brings back: the light where it lands times that surface's reflectivity. False when it leaves the
// scene. Nothing when it lands on the back of a surface (back), or on a triangle with no light: an instance's, or one at
// or past lookupCount
bool LandedOn(int3 cell, float3 start, float3 direction, float maxDistance, uint lookupCount, out float3 brought, out bool back)
{
	brought = float3(0, 0, 0);
	back = false;
	float distance;
	uint hit;
	float2 uv;
	if (!Closest(cell, start, direction, maxDistance, distance, hit, uv))
		return false;
	Tri tri = tris[hit];
	uint triangleId = triIds[hit];
	if (triangleId >= lookupCount)
		return true;
	uint4 lookup = lookupTriangles[triangleId];
	uint surfaceCount, vertexCount, stride;
	surfaces.GetDimensions(surfaceCount, stride);
	lookupVertices.GetDimensions(vertexCount, stride);
	if (lookup.x >= surfaceCount)
		return true;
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
		if (lookup.y >= vertexCount || lookup.z >= vertexCount || lookup.w >= vertexCount)
			return true;
		LookupVertex a = lookupVertices[lookup.y];
		LookupVertex b = lookupVertices[lookup.z];
		LookupVertex c = lookupVertices[lookup.w];
		float w0 = 1.0 - uv.x - uv.y;
		float2 luxel = a.luxel.xy * w0 + b.luxel.xy * uv.x + c.luxel.xy * uv.y - 0.5;
		seen = LightAtLuxel(surface, luxel.x, luxel.y);
		facing = normalize(a.normal.xyz * w0 + b.normal.xyz * uv.x + c.normal.xyz * uv.y);
	}
	back = dot(facing, direction) > 0.0;
	if (!back)
		brought = seen * surface.reflectivity.xyz;
	return true;
}

bool Landed(int3 cell, float3 start, float3 direction, float maxDistance, uint lookupCount, out float3 brought)
{
	bool back;
	return LandedOn(cell, start, direction, maxDistance, lookupCount, brought, back);
}
