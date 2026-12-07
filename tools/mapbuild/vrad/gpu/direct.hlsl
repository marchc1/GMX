// vrad's direct light (GatherSampleLightSSE) on points: each light's falloff times its dot with the point's normals,
// shadowed by the scene, added up into a colour per lightmap. gmx_gpu.h has the buffers as the C++ side fills them
#include "trace.hlsli"

struct DirectSample
{
	// from the corner of cell. w: the lightmaps, 1 or 4 when bumped
	float4 p;
	int4 cell;
	// the flat normal, then the bump normals
	float4 n[4];
};

struct Light
{
	// type, first direction, direction count
	uint4 info;
	// from the corner of cell. w: the distance falloff stops growing at
	float4 origin;
	int4 cell;
	// w: the spot exponent
	float4 normal;
	float4 intensity;
	// constant, linear, quadratic, stopdot2
	float4 attenuation;
	// stopdot, fade start, fade end
	float4 cone;
};

static const uint Point = 0;
static const uint Spot = 1;
static const uint Surface = 2;
static const uint Sun = 3;
static const uint SkyAmbient = 4;

[[vk::binding(9)]] StructuredBuffer<DirectSample> directSamples;
[[vk::binding(10)]] StructuredBuffer<Light> lights;
// a sun's or sky's rays: xyz the way, w how far
[[vk::binding(11)]] StructuredBuffer<float4> directions;
// 4 a sample
[[vk::binding(12)]] RWStructuredBuffer<float4> lit;

struct Push
{
	uint first;
	uint count;
	uint lightCount;
	uint softenCosine;
	// EQUAL_EPSILON
	float epsilon;
	// DIST_EPSILON
	float surfaceOffset;
};

[[vk::push_constant]] Push push;

// SoftenCosineSIMD
float Soften(float c)
{
	c = max(c, 0.0);
	return (c * c + c) * 0.5;
}

float Softened(float c)
{
	return push.softenCosine != 0 ? Soften(c) : c;
}

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= push.count)
		return;
	uint index = push.first + id.x;
	DirectSample sample = directSamples[index];
	float3 position = sample.p.xyz;
	int3 cell = sample.cell.xyz;
	uint maps = asuint(sample.p.w);
	float3 normals[4] = { sample.n[0].xyz, sample.n[1].xyz, sample.n[2].xyz, sample.n[3].xyz };
	float3 sum[4] = { float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0) };

	for (uint l = 0; l < push.lightCount; ++l)
	{
		Light light = lights[l];
		uint type = light.info.x;
		uint first = light.info.y;
		uint rays = light.info.z;
		float dots[4] = { 0.0, 0.0, 0.0, 0.0 };
		float falloff = 1.0;

		if (type == Sun)
		{
			float flat = Softened(max(-dot(normals[0], light.normal.xyz), 0.0));
			if (flat <= 0.0)
				continue;
			float visible = 0.0;
			for (uint r = 0; r < rays; ++r)
			{
				float4 ray = directions[first + r];
				if (!Occluded(cell, position, ray.xyz, ray.w))
					visible += 1.0;
			}
			float see = visible / rays;
			dots[0] = flat * see;
			// GMod softens the sun's bump dots, -softenCosine or not
			for (uint i = 1; i < maps; ++i)
				dots[i] = Soften(-dot(normals[i], light.normal.xyz)) * see;
		}
		else if (type == SkyAmbient)
		{
			float sumDot = 0.0;
			float possible[4] = { 0.0, 0.0, 0.0, 0.0 };
			float seen[4] = { 0.0, 0.0, 0.0, 0.0 };
			for (uint r = 0; r < rays; ++r)
			{
				float4 ray = directions[first + r];
				float d[4];
				d[0] = Softened(dot(normals[0], ray.xyz));
				if (!(d[0] > push.epsilon))
					continue;
				sumDot += d[0];
				possible[0] += 1.0;
				for (uint i = 1; i < maps; ++i)
				{
					d[i] = Softened(dot(normals[i], ray.xyz));
					if (d[i] > push.epsilon)
						possible[i] += 1.0;
					else
						d[i] = 0.0;
				}
				if (Occluded(cell, position, ray.xyz, ray.w))
					continue;
				for (uint k = 0; k < maps; ++k)
					seen[k] += d[k];
			}
			// the share of the hemisphere each normal could see
			for (uint k = 0; k < maps; ++k)
			{
				float scale = possible[0] > 0.0 ? possible[k] / possible[0] * sumDot : 0.0;
				dots[k] = scale > 0.0 ? seen[k] / scale : 0.0;
			}
		}
		else
		{
			float3 toLight = float3(light.cell.xyz - cell) * CellSize + (light.origin.xyz - position);
			float range2 = dot(toLight, toLight);
			float range = sqrt(range2);
			float3 delta = toLight / max(range, 1e-20);
			float flat = Softened(max(dot(delta, normals[0]), 0.0));
			bool fades = light.cone.z > light.cone.y;
			if (flat <= 0.0 || (fades && range > light.cone.z))
				continue;
			range = max(range, 1.0);
			float atDistance = min(range, light.origin.w);
			float3 toTarget = toLight;
			if (type == Point)
			{
				falloff = 1.0 / (light.attenuation.x + light.attenuation.y * atDistance + light.attenuation.z * atDistance * atDistance);
			}
			else if (type == Surface)
			{
				falloff = max(-dot(delta, light.normal.xyz), 0.0) / range2;
				toTarget += light.normal.xyz * push.surfaceOffset;
			}
			else
			{
				float spot = -dot(delta, light.normal.xyz);
				if (!(spot > light.attenuation.w))
					continue;
				falloff = spot / (light.attenuation.x + light.attenuation.y * atDistance + light.attenuation.z * atDistance * atDistance);
				// between the inner and outer cones
				if (spot <= light.cone.x)
				{
					float fringe = saturate((spot - light.attenuation.w) / (light.cone.x - light.attenuation.w));
					if (light.normal.w != 0.0 && light.normal.w != 1.0)
						fringe = pow(fringe, light.normal.w);
					falloff *= fringe;
				}
			}
			if (fades)
			{
				float t = 1.0 - saturate((range - light.cone.y) / (light.cone.z - light.cone.y));
				falloff *= t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
			}
			if (falloff == 0.0)
				continue;
			float reach = sqrt(dot(toTarget, toTarget));
			if (reach > 0.0 && Occluded(cell, position, toTarget / reach, reach))
				continue;
			dots[0] = flat;
			for (uint i = 1; i < maps; ++i)
				dots[i] = max(dot(normals[i], delta), 0.0);
		}

		// a light behind the surface lights none of its bump maps either
		if (!(dots[0] > 0.0))
			continue;
		for (uint k = 0; k < maps; ++k)
			sum[k] += light.intensity.xyz * (falloff * max(dots[k], 0.0));
	}
	for (uint k = 0; k < 4; ++k)
		lit[index * 4 + k] = float4(sum[k], 0.0);
}
