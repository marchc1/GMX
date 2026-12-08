// vrad's ambient samples, as ComputeAmbientFromSphericalSamples takes them: what rays in each of the 162 anorms
// directions bring back (the sky's ambient light where they leave the scene), into a cube. A point inside something, as
// vrad's InSolid has it, gets an empty cube with w 1 on its first face. gmx_gpu.h has the buffers
#include "landing.hlsli"

struct AmbientPoint
{
	// from the corner of cell
	float4 p;
	int4 cell;
};

[[vk::binding(7)]] StructuredBuffer<float4> directions;
[[vk::binding(14)]] StructuredBuffer<AmbientPoint> points;
// 6 a point: +x, -x, +y, -y, +z, -z
[[vk::binding(15)]] RWStructuredBuffer<float4> cubes;

struct Push
{
	uint first;
	uint count;
	uint rays;
	uint lookupCount;
	// xyz the sky's ambient light, w how far rays go
	float4 sky;
};

[[vk::push_constant]] Push push;

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= push.count)
		return;
	uint index = push.first + id.x;
	AmbientPoint at = points[index];
	int3 cell = at.cell.xyz;
	// inside: more than two of six rays along the axes land on the backs of surfaces
	const float3 axes[6] = { float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1) };
	uint backs = 0;
	for (uint a = 0; a < 6; ++a)
	{
		float3 brought;
		bool back;
		LandedOn(cell, at.p.xyz, axes[a], push.sky.w, push.lookupCount, brought, back);
		backs += back ? 1 : 0;
	}
	if (backs > 2)
	{
		for (uint j = 0; j < 6; ++j)
			cubes[index * 6 + j] = float4(0, 0, 0, j == 0 ? 1.0 : 0.0);
		return;
	}
	float3 sum[6] = { float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0) };
	float total[6] = { 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
	for (uint r = 0; r < push.rays; ++r)
	{
		float3 direction = directions[r].xyz;
		float3 brought;
		float3 radiance = Landed(cell, at.p.xyz, direction, push.sky.w, push.lookupCount, brought) ? brought : push.sky.xyz;
		float c[6] = { direction.x, -direction.x, direction.y, -direction.y, direction.z, -direction.z };
		for (uint j = 0; j < 6; ++j)
		{
			if (c[j] > 0.0)
			{
				total[j] += c[j];
				sum[j] += radiance * c[j];
			}
		}
	}
	for (uint j = 0; j < 6; ++j)
		cubes[index * 6 + j] = float4(total[j] > 0.0 ? sum[j] / total[j] : float3(0, 0, 0), 0.0);
}
