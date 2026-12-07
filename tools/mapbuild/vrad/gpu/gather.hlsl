// Light bounced onto points: rays about each point's normal, traced through the scene's BVH, reading the light where
// they land. gmx_gpu.h has the buffers as the C++ side fills them
#include "landing.hlsli"

struct Sample
{
	// from the corner of cell
	float4 p;
	int4 cell;
	float4 n;
};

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
		float3 brought;
		Landed(cell, start, direction, push.maxDistance, push.lookupCount, brought);
		sum += brought;
	}
	gathered[index] = float4(sum / push.rays, 0.0);
}
