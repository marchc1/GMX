#include "gmx/gpu/ray_tracer.h"

#include "gmx/gpu/bvh.h"
#include "gmx/log.h"

#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
#include <thread>
#include <chrono>
#include <cstring>
#include <format>
#include <mutex>
#include <optional>

using Microsoft::WRL::ComPtr;

namespace gmx::gpu
{
	namespace
	{
		constexpr const char* TraceShader = R"(
struct Node { float3 low; uint first; float3 high; uint count; };
struct Triangle { float3 a; uint index; float3 ab; uint unused0; float3 ac; uint unused1; };
struct Ray { float3 origin; float maxDistance; float3 direction; uint props; };
struct Point { float3 position; uint flags; float3 normal; uint row; float3 bump0; float3 bump1; float3 bump2; float spin; };
struct Lamp { float3 origin; int type; float3 intensity; float stopdot; float3 normal; float stopdot2; float exponent;
	float constantAttn; float linearAttn; float quadraticAttn; };
struct Light { float3 flat; float3 bump0; float3 bump1; float3 bump2; };

StructuredBuffer<Node> nodes : register(t0);
StructuredBuffer<Triangle> triangles : register(t1);
StructuredBuffer<Ray> rays : register(t2);
StructuredBuffer<Point> points : register(t3);
StructuredBuffer<float3> dome : register(t4);
StructuredBuffer<Lamp> lamps : register(t5);
StructuredBuffer<uint> sees : register(t6);
StructuredBuffer<float3> bounced : register(t7);
StructuredBuffer<float3> jitter : register(t8);
StructuredBuffer<Node> shellNodes : register(t9);
StructuredBuffer<Triangle> shellTriangles : register(t10);
RWStructuredBuffer<uint2> hits : register(u0);
RWStructuredBuffer<Light> lit : register(u1);
RWStructuredBuffer<Light> apart : register(u6);

cbuffer Batch : register(b0)
{
	uint rayCount;
	uint propsFrom;
	uint first;
	uint shellFrom;
};

cbuffer Shading : register(b1)
{
	float3 sun;
	float sunSpread;
	float3 toSun;
	uint sunRays;
	float3 ambient;
	uint terms;
	uint bounceRays;
	float lift;
	uint domeCount;
	uint lampCount;
	uint pointCount;
	uint firstPoint;
	uint jitterCount;
	uint split;
};

static const float Far = 1.0e6;
static const float Valid = 0.001;
static const uint None = 0xffffffff;

// the nearest triangle hit before reach, skipping those from skip on and those from skipLow up to skipHigh, or None.
// With any, the first found. Nearer children first
#define NEAREST(NAME, NODES, TRIANGLES) \
uint NAME(float3 origin, float3 direction, inout float reach, uint skip, uint skipLow, uint skipHigh, bool any, out float3 normal) \
{ \
	normal = float3(0, 0, 0); \
	float3 inverse = 1.0 / direction; \
	uint hit = None; \
	uint stack[48]; \
	int top = 0; \
	stack[top++] = 0; \
	[loop] while (top > 0) \
	{ \
		Node node = NODES[stack[--top]]; \
		if (node.count == 0) \
		{ \
			Node left = NODES[node.first]; \
			Node right = NODES[node.first + 1]; \
			float leftEntry = Entry(left, origin, inverse, reach); \
			float rightEntry = Entry(right, origin, inverse, reach); \
			if (leftEntry <= rightEntry) \
			{ \
				if (rightEntry < Miss) stack[top++] = node.first + 1; \
				if (leftEntry < Miss) stack[top++] = node.first; \
			} \
			else \
			{ \
				if (leftEntry < Miss) stack[top++] = node.first; \
				if (rightEntry < Miss) stack[top++] = node.first + 1; \
			} \
			continue; \
		} \
		for (uint i = node.first; i < node.first + node.count; ++i) \
		{ \
			Triangle t = TRIANGLES[i]; \
			if (t.index >= skip || (t.index >= skipLow && t.index < skipHigh)) \
				continue; \
			float3 p = cross(direction, t.ac); \
			float det = dot(t.ab, p); \
			if (det == 0.0) \
				continue; \
			float inv = 1.0 / det; \
			float3 s = origin - t.a; \
			float u = dot(s, p) * inv; \
			if (u < 0.0 || u > 1.0) \
				continue; \
			float3 q = cross(s, t.ab); \
			float v = dot(direction, q) * inv; \
			if (v < 0.0 || u + v > 1.0) \
				continue; \
			float d = dot(t.ac, q) * inv; \
			if (d > 0.0 && d < reach) \
			{ \
				reach = d; \
				hit = t.index; \
				normal = cross(t.ac, t.ab); \
				if (any) \
					return hit; \
			} \
		} \
	} \
	return hit; \
}

static const float Miss = 3.0e38;

// where a ray enters a node's box, Miss if it doesn't before reach
float Entry(Node node, float3 origin, float3 inverse, float reach)
{
	float3 a = (node.low - origin) * inverse;
	float3 b = (node.high - origin) * inverse;
	float3 near = min(a, b);
	float3 far = max(a, b);
	float entry = max(max(near.x, near.y), max(near.z, 0.0));
	float leave = min(min(far.x, far.y), min(far.z, reach));
	return entry <= leave ? entry : Miss;
}

NEAREST(Nearest, nodes, triangles)
NEAREST(NearestShell, shellNodes, shellTriangles)

[numthreads(64, 1, 1)]
void Trace(uint3 id : SV_DispatchThreadID)
{
	uint at = first + id.x;
	if (id.x >= rayCount)
		return;
	Ray ray = rays[at];
	float reach = ray.maxDistance;
	float3 normal;
#ifdef ANY_HIT
	uint hit = Nearest(ray.origin, ray.direction, reach, ray.props != 0 ? None : propsFrom, None, None, true, normal);
#else
	uint hit = Nearest(ray.origin, ray.direction, reach, ray.props != 0 ? None : propsFrom, None, None, false, normal);
#endif
	hits[at] = uint2(asuint(reach), hit);
}

bool Shell(uint hit)
{
	return hit >= shellFrom && hit < propsFrom;
}

// something before the sky shell
bool SkyBlocked(float3 origin, float3 direction)
{
	float reach = Far;
	float3 normal;
	NearestShell(origin, direction, reach, None, None, None, false, normal);
	return Nearest(origin, direction, reach, None, shellFrom, propsFrom, true, normal) != None;
}

// something but the sky shell first
bool Blocked(float3 origin, float3 direction, float reach)
{
	float3 normal;
	NearestShell(origin, direction, reach, None, None, None, false, normal);
	return Nearest(origin, direction, reach, None, shellFrom, propsFrom, true, normal) != None;
}

float Soften(float d)
{
	float c = max(d, 0.0);
	return (c * c + c) * 0.5;
}

RWStructuredBuffer<float4> rayResults : register(u2);

// a point's rays, in order: the sun's, the dome's, the lamps', the bounce's
uint SunRays() { return (terms & 1) ? (sunSpread > 0.0 ? max(1, sunRays) : 1) : 0; }
uint DomeRays() { return (terms & 2) ? domeCount : 0; }
uint LampRays() { return (terms & 12) ? lampCount : 0; }

float3 SunDirection(uint k)
{
	return k == 0 ? toSun : normalize(toSun + jitter[(k * 7) % jitterCount] * sunSpread);
}

float3 BounceDirection(Point p, uint k)
{
	float3 n = p.normal;
	float3 tangent = normalize(abs(n.z) < 0.9 ? cross(n, float3(0, 0, 1)) : cross(n, float3(1, 0, 0)));
	float3 bitangent = cross(n, tangent);
	float u = (k + 0.5) / bounceRays;
	float r = sqrt(u);
	float a = k * 2.39996323 + p.spin;
	return tangent * (r * cos(a)) + bitangent * (r * sin(a)) + n * sqrt(max(0.0, 1.0 - u));
}

bool Bumped(Point p) { return (p.flags & 1) != 0; }
// lit by the sun and lamps only
bool Hard(Point p) { return (p.flags & 2) != 0; }

// a lamp's light at a point before shadows, and where its ray goes. False for none
bool LampAt(Point p, Lamp lamp, uint l, out float3 strength, out float3 direction, out float3 toSource, out float face)
{
	strength = float3(0, 0, 0);
	toSource = float3(0, 0, 0);
	face = 0.0;
	direction = float3(0, 0, 1);
	uint term = lamp.type == 0 ? 8 : 4;
	if (!(terms & term) || sees[p.row * lampCount + l] == 0)
		return false;
	float3 delta = lamp.origin - p.position;
	float distance2 = dot(delta, delta);
	float distance = sqrt(distance2);
	if (distance <= 0.0)
		return false;
	direction = delta / distance;
	face = max(dot(p.normal, direction), 0.0);
	if (face <= 0.0 && !Bumped(p))
		return false;
	float evaluated = max(distance, 1.0);
	float falloff = 0.0;
	float3 source = lamp.origin;
	if (lamp.type == 1)
		falloff = 1.0 / (lamp.constantAttn + lamp.linearAttn * evaluated + lamp.quadraticAttn * evaluated * evaluated);
	else if (lamp.type == 0)
	{
		falloff = max(-dot(direction, lamp.normal), 0.0) / distance2;
		source += lamp.normal * 0.03125;
	}
	else if (lamp.type == 2)
	{
		float dot2 = -dot(direction, lamp.normal);
		if (dot2 <= lamp.stopdot2)
			return false;
		falloff = dot2 / (lamp.constantAttn + lamp.linearAttn * evaluated + lamp.quadraticAttn * evaluated * evaluated);
		if (dot2 <= lamp.stopdot)
		{
			float mult = saturate((dot2 - lamp.stopdot2) / (lamp.stopdot - lamp.stopdot2));
			if (lamp.exponent != 0.0 && lamp.exponent != 1.0)
				mult = pow(mult, lamp.exponent);
			falloff *= mult;
		}
	}
	else
		return false;
	if (!(falloff > 0.0))
		return false;
	strength = lamp.intensity * falloff;
	if (max(strength.x, max(strength.y, strength.z)) < 0.5)
		return false;
	toSource = source - (p.position + p.normal * lift);
	return true;
}

static const uint FirstSun = 4;
static const uint AdaptiveDome = 64;
static const uint DomeStride = 4;

// whether a ray is among those every point casts first. The rest go only where those disagree
bool First(uint k)
{
	if (k < SunRays())
		return k < FirstSun;
	k -= SunRays();
	if (k < DomeRays())
		return domeCount < AdaptiveDome || k % DomeStride == 0;
	// lamps only where they can light the point, listed
	return k - DomeRays() >= LampRays();
}

// one ray of one point: 1 where it gets through, or the light a bounce ray brings back
float4 TraceOne(uint local, uint k)
{
	Point p = points[firstPoint + local];
	float3 origin = p.position + p.normal * lift;
	float4 result = float4(0, 0, 0, 0);
	if (k < SunRays())
	{
		float3 direction = SunDirection(k);
		if (max(dot(p.normal, toSun), 0.0) > 0.0 && any(sun > 0.0) && direction.z > 0.0 && !SkyBlocked(origin, direction))
			result.x = 1.0;
	}
	else if ((k -= SunRays()) < DomeRays())
	{
		float3 direction = dome[k];
		if (!Hard(p) && dot(p.normal, direction) > Valid && direction.z > 0.0 && any(ambient > 0.0) && !SkyBlocked(origin, direction))
			result.x = 1.0;
	}
	else if ((k -= DomeRays()) < LampRays())
	{
		float3 strength, direction, toSource;
		float face;
		if (LampAt(p, lamps[k], k, strength, direction, toSource, face))
		{
			float reach = length(toSource);
			if (!(reach > 0.0 && Blocked(origin, toSource / reach, reach - lift)))
				result.x = 1.0;
		}
	}
	else if (!Hard(p))
	{
		k -= LampRays();
		float3 direction = BounceDirection(p, k);
		float reach = Far;
		float3 hitNormal;
		uint hit = Nearest(origin, direction, reach, None, None, None, false, hitNormal);
		if (hit != None && !Shell(hit) && dot(hitNormal, direction) < 0.0)
			result.xyz = bounced[hit];
	}
	return result;
}

uint PerPoint() { return SunRays() + DomeRays() + LampRays() + bounceRays; }

uint FirstSunRays() { return min(SunRays(), FirstSun); }
uint FirstDomeRays() { return DomeRays() >= AdaptiveDome ? (DomeRays() + DomeStride - 1) / DomeStride : DomeRays(); }
uint FirstRays() { return FirstSunRays() + FirstDomeRays() + bounceRays; }

// every point's first rays, a thread each
[numthreads(64, 1, 1)]
void ShadeRays(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= pointCount * FirstRays())
		return;
	uint local = id.x / FirstRays();
	uint f = id.x % FirstRays();
	uint k;
	if (f < FirstSunRays())
		k = f;
	else if ((f -= FirstSunRays()) < FirstDomeRays())
		k = SunRays() + (DomeRays() >= AdaptiveDome ? f * DomeStride : f);
	else
		k = SunRays() + DomeRays() + LampRays() + (f - FirstDomeRays());
	rayResults[local * PerPoint() + k] = TraceOne(local, k);
}

RWStructuredBuffer<uint2> pending : register(u3);
RWBuffer<uint> counter : register(u4);

// where a point's first rays agree, the rest are taken to agree. Where they don't, the rest are listed
[numthreads(64, 1, 1)]
void ShadeDecide(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= pointCount)
		return;
	Point p = points[firstPoint + id.x];
	uint base = id.x * PerPoint();
	if (SunRays() > FirstSun)
	{
		float visible = 0.0;
		for (uint k = 0; k < FirstSun; ++k)
			visible += rayResults[base + k].x;
		bool split = visible > 0.0 && visible < FirstSun;
		for (uint k = FirstSun; k < SunRays(); ++k)
		{
			if (split)
			{
				uint slot;
				InterlockedAdd(counter[0], 1, slot);
				pending[slot] = uint2(id.x, k);
			}
			else
				rayResults[base + k] = float4(visible > 0.0 ? 1.0 : 0.0, 0, 0, 0);
		}
	}
	base += SunRays();
	if (DomeRays() >= AdaptiveDome && !Hard(p))
	{
		bool open = false, blocked = false;
		for (uint k = 0; k < domeCount; k += DomeStride)
		{
			float3 direction = dome[k];
			if (dot(p.normal, direction) <= Valid || direction.z <= 0.0)
				continue;
			if (rayResults[base + k].x > 0.5)
				open = true;
			else
				blocked = true;
		}
		for (uint k = 0; k < domeCount; ++k)
		{
			if (k % DomeStride == 0)
				continue;
			if (open && blocked)
			{
				uint slot;
				InterlockedAdd(counter[0], 1, slot);
				pending[slot] = uint2(id.x, SunRays() + k);
			}
			else
				rayResults[base + k] = float4(open ? 1.0 : 0.0, 0, 0, 0);
		}
	}
	base += DomeRays();
	for (uint l = 0; l < LampRays(); ++l)
	{
		float3 strength, direction, toSource;
		float face;
		if (LampAt(p, lamps[l], l, strength, direction, toSource, face))
		{
			uint slot;
			InterlockedAdd(counter[0], 1, slot);
			pending[slot] = uint2(id.x, SunRays() + DomeRays() + l);
		}
		else
			rayResults[base + l] = float4(0, 0, 0, 0);
	}
}

RWBuffer<uint> arguments : register(u5);

[numthreads(1, 1, 1)]
void ShadeArguments(uint3 id : SV_DispatchThreadID)
{
	arguments[0] = (counter[0] + 63) / 64;
	arguments[1] = 1;
	arguments[2] = 1;
}

// the rays listed
[numthreads(64, 1, 1)]
void ShadeRest(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= counter[0])
		return;
	uint2 ray = pending[id.x];
	rayResults[ray.x * PerPoint() + ray.y] = TraceOne(ray.x, ray.y);
}

// a point's rays added up as vrad weighs them
[numthreads(64, 1, 1)]
void Shade(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= pointCount)
		return;
	uint at = firstPoint + id.x;
	Point p = points[at];
	uint base = id.x * PerPoint();
	float3 bump[3] = {p.bump0, p.bump1, p.bump2};
	bool bumped = Bumped(p);
	// the sun and lamps, then the sky and bounce
	float3 gathered[4] = {float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0)};
	float3 soft[4] = {float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0)};

	// the sun, over its spread
	float facing = max(dot(p.normal, toSun), 0.0);
	if (SunRays() > 0 && facing > 0.0 && any(sun > 0.0))
	{
		float visible = 0.0;
		for (uint k = 0; k < SunRays(); ++k)
			visible += rayResults[base + k].x;
		float see = visible / SunRays();
		gathered[0] += sun * facing * see;
		if (bumped)
		{
			for (int i = 0; i < 3; ++i)
				gathered[i + 1] += sun * Soften(dot(bump[i], toSun)) * see;
		}
	}
	base += SunRays();

	// the sky: the share of the dome's dot products that reaches it
	if (DomeRays() > 0 && any(ambient > 0.0) && !Hard(p))
	{
		float sumdot = 0.0;
		float possible[4] = {0, 0, 0, 0};
		float seen[4] = {0, 0, 0, 0};
		for (uint k = 0; k < domeCount; ++k)
		{
			float3 direction = dome[k];
			float dots[4] = {dot(p.normal, direction), 0, 0, 0};
			if (dots[0] <= Valid)
				continue;
			sumdot += dots[0];
			possible[0] += 1.0;
			if (bumped)
			{
				for (int i = 0; i < 3; ++i)
				{
					float d = dot(bump[i], direction);
					dots[i + 1] = d > Valid ? d : 0.0;
					possible[i + 1] += d > Valid ? 1.0 : 0.0;
				}
			}
			if (direction.z <= 0.0 || rayResults[base + k].x < 0.5)
				continue;
			for (int i = 0; i < 4; ++i)
				seen[i] += dots[i];
		}
		for (int i = 0; i < (bumped ? 4 : 1); ++i)
		{
			if (sumdot <= 0.0 || possible[i] <= 0.0)
				continue;
			soft[i] += ambient * (seen[i] / (sumdot * possible[i] / possible[0]));
		}
	}
	base += DomeRays();

	// lamps and glowing surfaces
	for (uint l = 0; l < LampRays(); ++l)
	{
		float3 strength, direction, toSource;
		float face;
		if (!LampAt(p, lamps[l], l, strength, direction, toSource, face) || rayResults[base + l].x < 0.5)
			continue;
		gathered[0] += strength * face;
		if (bumped)
		{
			for (int i = 0; i < 3; ++i)
				gathered[i + 1] += strength * max(dot(bump[i], direction), 0.0);
		}
	}
	base += LampRays();
	if (!bumped)
	{
		gathered[1] = gathered[2] = gathered[3] = gathered[0];
		soft[1] = soft[2] = soft[3] = soft[0];
	}

	// one bounce: what the triangles the rays hit reflect
	if (bounceRays > 0 && !Hard(p))
	{
		float3 sum = float3(0, 0, 0);
		for (uint k = 0; k < bounceRays; ++k)
			sum += rayResults[base + k].xyz;
		float3 indirect = sum / bounceRays;
		for (int i = 0; i < 4; ++i)
			soft[i] += indirect;
	}

	if (split == 0)
	{
		for (int i = 0; i < 4; ++i)
			gathered[i] += soft[i];
	}
	Light light;
	light.flat = gathered[0];
	light.bump0 = gathered[1];
	light.bump1 = gathered[2];
	light.bump2 = gathered[3];
	lit[at] = light;
	if (split != 0)
	{
		light.flat = soft[0];
		light.bump0 = soft[1];
		light.bump1 = soft[2];
		light.bump2 = soft[3];
		apart[at] = light;
	}
}
)";

		/// Rays in a dispatch: 65535 groups of 64
		constexpr std::size_t DispatchRays = 65535 * 64;
		/// Rays uploaded at a time
		constexpr std::size_t BatchRays = 1 << 21;

		struct BatchConstants
		{
			std::uint32_t rayCount = 0;
			std::uint32_t propsFrom = 0;
			std::uint32_t first = 0;
			std::uint32_t shellFrom = 0;
		};

		struct ShadingConstants
		{
			math::Vector3f sun;
			float sunSpread = 0.0f;
			math::Vector3f toSun;
			std::uint32_t sunRays = 0;
			math::Vector3f ambient;
			std::uint32_t terms = 0;
			std::uint32_t bounceRays = 0;
			float lift = 0.0f;
			std::uint32_t domeCount = 0;
			std::uint32_t lampCount = 0;
			std::uint32_t pointCount = 0;
			std::uint32_t firstPoint = 0;
			std::uint32_t jitterCount = 0;
			std::uint32_t split = 0;
		};
		static_assert(sizeof(ShadingConstants) % 16 == 0);

		/// Rays in a batch, waited for before the next
		constexpr std::size_t ShadeRays = 262144;

		struct Device
		{
			std::mutex mutex;
			ComPtr<ID3D11Device> device;
			ComPtr<ID3D11DeviceContext> context;
			ComPtr<ID3D11ComputeShader> closest;
			ComPtr<ID3D11ComputeShader> any;
			ComPtr<ID3D11ComputeShader> shade;
			ComPtr<ID3D11ComputeShader> shadeRays;
			ComPtr<ID3D11ComputeShader> shadeDecide;
			ComPtr<ID3D11ComputeShader> shadeArguments;
			ComPtr<ID3D11ComputeShader> shadeRest;
			ComPtr<ID3D11Buffer> constants;
			ComPtr<ID3D11Buffer> shading;
			ComPtr<ID3D11Query> done;
			ComPtr<ID3D11Buffer> rays;
			ComPtr<ID3D11ShaderResourceView> raysView;
			ComPtr<ID3D11Buffer> hits;
			ComPtr<ID3D11UnorderedAccessView> hitsView;
			ComPtr<ID3D11Buffer> readback;
			std::string name;
			std::string failure;
		};

		using CreateDeviceFn = decltype(&D3D11CreateDevice);
		using CompileFn = decltype(&D3DCompile);

		std::optional<ComPtr<ID3D11ComputeShader>> Compile(Device& device, CompileFn compile, const char* entry, bool any)
		{
			D3D_SHADER_MACRO defines[] = {{"ANY_HIT", "1"}, {nullptr, nullptr}};
			ComPtr<ID3DBlob> code, errors;
			if (FAILED(compile(TraceShader, std::strlen(TraceShader), "gmx_trace", any ? defines : nullptr, nullptr, entry, "cs_5_0",
					D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors)))
			{
				device.failure = std::format("the trace shader doesn't compile: {}",
					errors ? std::string(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize()) : "no errors given");
				return std::nullopt;
			}
			ComPtr<ID3D11ComputeShader> shader;
			if (FAILED(device.device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader)))
			{
				device.failure = "the trace shader can't be made";
				return std::nullopt;
			}
			return shader;
		}

		ComPtr<ID3D11Buffer> StructuredBuffer(ID3D11Device* device, UINT stride, UINT count, UINT bind, const void* data,
			D3D11_USAGE usage = D3D11_USAGE_DEFAULT, UINT cpu = 0)
		{
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = stride * std::max(count, 1u);
			desc.Usage = usage;
			desc.BindFlags = bind;
			desc.CPUAccessFlags = cpu;
			desc.MiscFlags = bind ? D3D11_RESOURCE_MISC_BUFFER_STRUCTURED : 0;
			desc.StructureByteStride = bind ? stride : 0;
			D3D11_SUBRESOURCE_DATA initial{data, 0, 0};
			ComPtr<ID3D11Buffer> buffer;
			device->CreateBuffer(&desc, data ? &initial : nullptr, &buffer);
			return buffer;
		}

		ComPtr<ID3D11ShaderResourceView> ViewOf(ID3D11Device* device, ID3D11Buffer* buffer, UINT count)
		{
			D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
			desc.Format = DXGI_FORMAT_UNKNOWN;
			desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			desc.Buffer.NumElements = std::max(count, 1u);
			ComPtr<ID3D11ShaderResourceView> view;
			if (buffer)
				device->CreateShaderResourceView(buffer, &desc, &view);
			return view;
		}

		Device* Make()
		{
			auto device = std::make_unique<Device>();
			auto* d3d11 = LoadLibraryA("d3d11.dll");
			auto* compiler = LoadLibraryA("d3dcompiler_47.dll");
			auto create = d3d11 ? reinterpret_cast<CreateDeviceFn>(GetProcAddress(d3d11, "D3D11CreateDevice")) : nullptr;
			auto compile = compiler ? reinterpret_cast<CompileFn>(GetProcAddress(compiler, "D3DCompile")) : nullptr;
			if (!create || !compile)
			{
				device->failure = !create ? "no d3d11.dll" : "no d3dcompiler_47.dll";
				return device.release();
			}
			D3D_FEATURE_LEVEL wanted = D3D_FEATURE_LEVEL_11_0;
			if (FAILED(create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &wanted, 1, D3D11_SDK_VERSION, &device->device, nullptr,
					&device->context)))
			{
				device->failure = "no DirectX 11 GPU";
				return device.release();
			}
			ComPtr<IDXGIDevice> dxgi;
			ComPtr<IDXGIAdapter> adapter;
			DXGI_ADAPTER_DESC desc{};
			if (SUCCEEDED(device->device.As(&dxgi)) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&desc)))
			{
				char name[128] = {};
				WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, name, sizeof(name) - 1, nullptr, nullptr);
				device->name = name;
			}
			auto closest = Compile(*device, compile, "Trace", false);
			auto any = closest ? Compile(*device, compile, "Trace", true) : std::nullopt;
			auto shade = any ? Compile(*device, compile, "Shade", false) : std::nullopt;
			auto shadeRays = shade ? Compile(*device, compile, "ShadeRays", false) : std::nullopt;
			auto shadeDecide = shadeRays ? Compile(*device, compile, "ShadeDecide", false) : std::nullopt;
			auto shadeArguments = shadeDecide ? Compile(*device, compile, "ShadeArguments", false) : std::nullopt;
			auto shadeRest = shadeArguments ? Compile(*device, compile, "ShadeRest", false) : std::nullopt;
			if (!closest || !any || !shade || !shadeRays || !shadeDecide || !shadeArguments || !shadeRest)
			{
				device->device.Reset();
				return device.release();
			}
			device->closest = *closest;
			device->any = *any;
			device->shade = *shade;
			device->shadeRays = *shadeRays;
			device->shadeDecide = *shadeDecide;
			device->shadeArguments = *shadeArguments;
			device->shadeRest = *shadeRest;
			D3D11_BUFFER_DESC shading{};
			shading.ByteWidth = sizeof(ShadingConstants);
			shading.Usage = D3D11_USAGE_DEFAULT;
			shading.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			device->device->CreateBuffer(&shading, nullptr, &device->shading);
			D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0};
			device->device->CreateQuery(&query, &device->done);
			D3D11_BUFFER_DESC constants{};
			constants.ByteWidth = sizeof(BatchConstants);
			constants.Usage = D3D11_USAGE_DEFAULT;
			constants.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
			device->device->CreateBuffer(&constants, nullptr, &device->constants);
			auto* d = device->device.Get();
			device->rays = StructuredBuffer(d, sizeof(Ray), BatchRays, D3D11_BIND_SHADER_RESOURCE, nullptr);
			device->raysView = ViewOf(d, device->rays.Get(), BatchRays);
			device->hits = StructuredBuffer(d, sizeof(Hit), BatchRays, D3D11_BIND_UNORDERED_ACCESS, nullptr);
			D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
			uav.Format = DXGI_FORMAT_UNKNOWN;
			uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			uav.Buffer.NumElements = BatchRays;
			if (device->hits)
				d->CreateUnorderedAccessView(device->hits.Get(), &uav, &device->hitsView);
			device->readback = StructuredBuffer(d, sizeof(Hit), BatchRays, 0, nullptr, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
			if (!device->constants || !device->shading || !device->done || !device->raysView || !device->hitsView ||
				!device->readback)
			{
				device->failure = "its buffers can't be made";
				device->device.Reset();
				return device.release();
			}
			Log::Info("GPU ray tracing on {}", device->name);
			return device.release();
		}

		Device& Shared()
		{
			// kept for the process
			static Device* device = Make();
			return *device;
		}
	}

	struct RayTracer::Buffers
	{
		ComPtr<ID3D11Buffer> nodes;
		ComPtr<ID3D11ShaderResourceView> nodesView;
		ComPtr<ID3D11Buffer> triangles;
		ComPtr<ID3D11ShaderResourceView> trianglesView;
		/// The sky shell's triangles alone
		ComPtr<ID3D11Buffer> shellNodes;
		ComPtr<ID3D11ShaderResourceView> shellNodesView;
		ComPtr<ID3D11Buffer> shellTriangles;
		ComPtr<ID3D11ShaderResourceView> shellTrianglesView;
		std::uint32_t propsFrom = UINT32_MAX;
		std::uint32_t shellFrom = UINT32_MAX;
		bool empty = true;
	};

	bool RayTracingAvailable()
	{
		return Shared().device != nullptr;
	}

	std::string RayTracingDevice()
	{
		auto& device = Shared();
		return device.device ? device.name : device.failure;
	}

	RayTracer::RayTracer(std::unique_ptr<Buffers> buffers) : buffers_(std::move(buffers)) {}

	RayTracer::~RayTracer() = default;

	std::unique_ptr<RayTracer> RayTracer::Make(std::span<const math::Vector3f> corners, std::size_t propsFrom, std::size_t shellFrom)
	{
		auto& device = Shared();
		if (!device.device)
			return nullptr;
		auto standIn = [](Bvh& bvh) {
			if (bvh.nodes.empty())
			{
				// a leaf with one flat triangle, which nothing hits
				bvh.nodes.push_back({{}, 0, {}, 1});
				bvh.triangles.push_back({});
			}
		};
		auto bvh = BuildBvh(corners);
		standIn(bvh);
		auto shellLow = std::min(shellFrom, corners.size() / 3), shellHigh = std::min(propsFrom, corners.size() / 3);
		auto shell = BuildBvh(corners.subspan(shellLow * 3, shellHigh > shellLow ? (shellHigh - shellLow) * 3 : 0));
		standIn(shell);
		auto buffers = std::make_unique<Buffers>();
		buffers->propsFrom = static_cast<std::uint32_t>(std::min<std::size_t>(propsFrom, UINT32_MAX));
		buffers->shellFrom = static_cast<std::uint32_t>(std::min<std::size_t>({shellFrom, propsFrom, UINT32_MAX}));
		buffers->empty = false;
		{
			std::lock_guard lock(device.mutex);
			auto* d = device.device.Get();
			buffers->nodes = StructuredBuffer(d, sizeof(BvhNode), static_cast<UINT>(bvh.nodes.size()), D3D11_BIND_SHADER_RESOURCE, bvh.nodes.data(),
				D3D11_USAGE_IMMUTABLE);
			buffers->nodesView = ViewOf(d, buffers->nodes.Get(), static_cast<UINT>(bvh.nodes.size()));
			buffers->triangles = StructuredBuffer(d, sizeof(BvhTriangle), static_cast<UINT>(bvh.triangles.size()), D3D11_BIND_SHADER_RESOURCE,
				bvh.triangles.data(), D3D11_USAGE_IMMUTABLE);
			buffers->trianglesView = ViewOf(d, buffers->triangles.Get(), static_cast<UINT>(bvh.triangles.size()));
			buffers->shellNodes = StructuredBuffer(d, sizeof(BvhNode), static_cast<UINT>(shell.nodes.size()), D3D11_BIND_SHADER_RESOURCE,
				shell.nodes.data(), D3D11_USAGE_IMMUTABLE);
			buffers->shellNodesView = ViewOf(d, buffers->shellNodes.Get(), static_cast<UINT>(shell.nodes.size()));
			buffers->shellTriangles = StructuredBuffer(d, sizeof(BvhTriangle), static_cast<UINT>(shell.triangles.size()),
				D3D11_BIND_SHADER_RESOURCE, shell.triangles.data(), D3D11_USAGE_IMMUTABLE);
			buffers->shellTrianglesView = ViewOf(d, buffers->shellTriangles.Get(), static_cast<UINT>(shell.triangles.size()));
			if (!buffers->nodesView || !buffers->trianglesView || !buffers->shellNodesView || !buffers->shellTrianglesView)
				return nullptr;
		}
		return std::unique_ptr<RayTracer>(new RayTracer(std::move(buffers)));
	}

	bool RayTracer::Occluded(std::span<const Ray> rays, std::span<std::uint8_t> out) const
	{
		std::vector<Hit> hits(rays.size());
		if (!Trace(rays, hits, true))
			return false;
		for (std::size_t i = 0; i < rays.size() && i < out.size(); ++i)
			out[i] = hits[i].triangle != NoHit;
		return true;
	}

	bool RayTracer::Closest(std::span<const Ray> rays, std::span<Hit> out) const
	{
		return Trace(rays, out, false);
	}

	bool RayTracer::Trace(std::span<const Ray> rays, std::span<Hit> out, bool any) const
	{
		if (buffers_->empty)
		{
			for (std::size_t i = 0; i < rays.size() && i < out.size(); ++i)
				out[i] = {rays[i].maxDistance, NoHit};
			return true;
		}
		auto& device = Shared();
		std::lock_guard lock(device.mutex);
		auto* c = device.context.Get();
		ID3D11ShaderResourceView* views[] = {buffers_->nodesView.Get(), buffers_->trianglesView.Get(), device.raysView.Get()};
		ID3D11UnorderedAccessView* uavs[] = {device.hitsView.Get()};
		ID3D11Buffer* constants[] = {device.constants.Get()};
		c->CSSetShader(any ? device.any.Get() : device.closest.Get(), nullptr, 0);
		c->CSSetShaderResources(0, 3, views);
		c->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
		c->CSSetConstantBuffers(0, 1, constants);
		for (std::size_t from = 0; from < rays.size(); from += BatchRays)
		{
			auto count = std::min(BatchRays, rays.size() - from);
			D3D11_BOX box{0, 0, 0, static_cast<UINT>(count * sizeof(Ray)), 1, 1};
			c->UpdateSubresource(device.rays.Get(), 0, &box, rays.data() + from, 0, 0);
			for (std::size_t at = 0; at < count; at += DispatchRays)
			{
				BatchConstants batch{static_cast<std::uint32_t>(std::min(DispatchRays, count - at)), buffers_->propsFrom, static_cast<std::uint32_t>(at),
					buffers_->shellFrom};
				c->UpdateSubresource(device.constants.Get(), 0, nullptr, &batch, 0, 0);
				c->Dispatch(static_cast<UINT>((batch.rayCount + 63) / 64), 1, 1);
			}
			D3D11_BOX copied{0, 0, 0, static_cast<UINT>(count * sizeof(Hit)), 1, 1};
			c->CopySubresourceRegion(device.readback.Get(), 0, 0, 0, 0, device.hits.Get(), 0, &copied);
			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(c->Map(device.readback.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
				return false;
			std::memcpy(out.data() + from, mapped.pData, std::min(count, out.size() - std::min(from, out.size())) * sizeof(Hit));
			c->Unmap(device.readback.Get(), 0);
		}
		ID3D11ShaderResourceView* noViews[3] = {};
		ID3D11UnorderedAccessView* noUavs[1] = {};
		c->CSSetShaderResources(0, 3, noViews);
		c->CSSetUnorderedAccessViews(0, 1, noUavs, nullptr);
		return true;
	}

	namespace
	{
		template <class T>
		ComPtr<ID3D11ShaderResourceView> Upload(ID3D11Device* device, std::span<const T> items, ComPtr<ID3D11Buffer>& buffer)
		{
			// never empty: one zeroed item stands in
			T stand{};
			const void* data = items.empty() ? &stand : items.data();
			auto count = static_cast<UINT>(std::max<std::size_t>(items.size(), 1));
			buffer = StructuredBuffer(device, sizeof(T), count, D3D11_BIND_SHADER_RESOURCE, data, D3D11_USAGE_IMMUTABLE);
			return ViewOf(device, buffer.Get(), count);
		}
	}

	bool RayTracer::Shade(std::span<const ShadePoint> points, const ShadeSettings& settings, std::span<const math::Vector3f> dome,
		std::span<const math::Vector3f> jitter, std::span<const ShadeLamp> lamps, std::span<const std::uint8_t> sees,
		std::span<const math::Vector3f> bounced, std::span<ShadeLight> out, std::span<ShadeLight> soft) const
	{
		if (points.empty())
			return true;
		auto& device = Shared();
		std::lock_guard lock(device.mutex);
		auto* d = device.device.Get();
		auto* c = device.context.Get();
		std::vector<std::uint32_t> seen(sees.begin(), sees.end());
		ComPtr<ID3D11Buffer> pointBuffer, domeBuffer, jitterBuffer, lampBuffer, seesBuffer, bouncedBuffer;
		auto pointView = Upload(d, points, pointBuffer);
		auto domeView = Upload(d, dome, domeBuffer);
		auto jitterView = Upload(d, jitter, jitterBuffer);
		auto lampView = Upload(d, lamps, lampBuffer);
		auto seesView = Upload(d, std::span<const std::uint32_t>(seen), seesBuffer);
		auto bouncedView = Upload(d, bounced, bouncedBuffer);
		auto count = static_cast<UINT>(points.size());
		auto uavOf = [&](ID3D11Buffer* buffer, UINT elements) {
			ComPtr<ID3D11UnorderedAccessView> view;
			if (!buffer)
				return view;
			D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
			uav.Format = DXGI_FORMAT_UNKNOWN;
			uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			uav.Buffer.NumElements = elements;
			d->CreateUnorderedAccessView(buffer, &uav, &view);
			return view;
		};
		std::size_t perPoint = ((settings.terms & ShadeSun) ? (settings.sunSpread > 0.0f ? std::max(1u, settings.sunRays) : 1u) : 0u) +
			((settings.terms & ShadeSky) ? dome.size() : 0) + ((settings.terms & (ShadeLamps | ShadeSurfaces)) ? lamps.size() : 0) +
			settings.bounceRays;
		// as the shader counts them
		std::size_t sunRays = (settings.terms & ShadeSun) ? (settings.sunSpread > 0.0f ? std::max(1u, settings.sunRays) : 1u) : 0u;
		std::size_t domeRays = (settings.terms & ShadeSky) ? dome.size() : 0;
		std::size_t firstRays = std::min<std::size_t>(sunRays, 4) + (domeRays >= 64 ? (domeRays + 3) / 4 : domeRays) + settings.bounceRays;
		std::size_t batchPoints = std::max<std::size_t>(1, ShadeRays / std::max<std::size_t>(firstRays, 1));
		auto resultCount = static_cast<UINT>(std::max<std::size_t>(1, std::min(points.size(), batchPoints) * perPoint));
		bool split = !soft.empty();
		auto lit = StructuredBuffer(d, sizeof(ShadeLight), count, D3D11_BIND_UNORDERED_ACCESS, nullptr);
		auto apart = StructuredBuffer(d, sizeof(ShadeLight), split ? count : 1, D3D11_BIND_UNORDERED_ACCESS, nullptr);
		auto results = StructuredBuffer(d, 16, resultCount, D3D11_BIND_UNORDERED_ACCESS, nullptr);
		auto pending = StructuredBuffer(d, 8, resultCount, D3D11_BIND_UNORDERED_ACCESS, nullptr);
		auto litView = uavOf(lit.Get(), count);
		auto apartView = uavOf(apart.Get(), split ? count : 1);
		auto resultsView = uavOf(results.Get(), resultCount);
		auto pendingView = uavOf(pending.Get(), resultCount);
		// a count, and the arguments of the dispatch that traces as many rays
		auto typed = [&](UINT elements, UINT misc, ComPtr<ID3D11Buffer>& buffer) {
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = elements * 4;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
			desc.MiscFlags = misc;
			ComPtr<ID3D11UnorderedAccessView> view;
			if (FAILED(d->CreateBuffer(&desc, nullptr, &buffer)))
				return view;
			D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
			uav.Format = DXGI_FORMAT_R32_UINT;
			uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
			uav.Buffer.NumElements = elements;
			d->CreateUnorderedAccessView(buffer.Get(), &uav, &view);
			return view;
		};
		ComPtr<ID3D11Buffer> counter, arguments;
		auto counterView = typed(1, 0, counter);
		auto argumentsView = typed(3, D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS, arguments);
		auto readback = StructuredBuffer(d, sizeof(ShadeLight), count, 0, nullptr, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ);
		auto apartReadback = split ? StructuredBuffer(d, sizeof(ShadeLight), count, 0, nullptr, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ)
								   : ComPtr<ID3D11Buffer>();
		if (!pointView || !domeView || !jitterView || !lampView || !seesView || !bouncedView || !litView || !apartView || !resultsView ||
			!pendingView || !counterView || !argumentsView || !readback || (split && !apartReadback))
			return false;

		BatchConstants batch{0, buffers_->propsFrom, 0, buffers_->shellFrom};
		c->UpdateSubresource(device.constants.Get(), 0, nullptr, &batch, 0, 0);
		ID3D11ShaderResourceView* views[] = {buffers_->nodesView.Get(), buffers_->trianglesView.Get(), nullptr, pointView.Get(), domeView.Get(),
			lampView.Get(), seesView.Get(), bouncedView.Get(), jitterView.Get(), buffers_->shellNodesView.Get(),
			buffers_->shellTrianglesView.Get()};
		ID3D11UnorderedAccessView* uavs[] = {nullptr, litView.Get(), resultsView.Get(), pendingView.Get(), counterView.Get(), nullptr,
			apartView.Get()};
		ID3D11UnorderedAccessView* withArguments[] = {argumentsView.Get()};
		ID3D11UnorderedAccessView* noArguments[] = {nullptr};
		ID3D11Buffer* constants[] = {device.constants.Get(), device.shading.Get()};
		c->CSSetShaderResources(0, 11, views);
		c->CSSetUnorderedAccessViews(0, 7, uavs, nullptr);
		c->CSSetConstantBuffers(0, 2, constants);
		ShadingConstants shading{settings.sun, settings.sunSpread, settings.toSun, settings.sunRays, settings.ambient, settings.terms,
			settings.bounceRays, settings.lift, static_cast<std::uint32_t>(dome.size()), static_cast<std::uint32_t>(lamps.size()), 0, 0,
			static_cast<std::uint32_t>(std::max<std::size_t>(jitter.size(), 1)), split ? 1u : 0u};
		float share = std::clamp(settings.share, 0.05f, 1.0f);
		for (std::size_t from = 0; from < points.size(); from += batchPoints)
		{
			auto started = std::chrono::steady_clock::now();
			shading.firstPoint = static_cast<std::uint32_t>(from);
			shading.pointCount = static_cast<std::uint32_t>(std::min(batchPoints, points.size() - from));
			c->UpdateSubresource(device.shading.Get(), 0, nullptr, &shading, 0, 0);
			if (perPoint > 0)
			{
				const UINT zero[4] = {};
				c->ClearUnorderedAccessViewUint(counterView.Get(), zero);
				c->CSSetShader(device.shadeRays.Get(), nullptr, 0);
				c->Dispatch(static_cast<UINT>((shading.pointCount * firstRays + 63) / 64), 1, 1);
				c->CSSetShader(device.shadeDecide.Get(), nullptr, 0);
				c->Dispatch((shading.pointCount + 63) / 64, 1, 1);
				c->CSSetUnorderedAccessViews(5, 1, withArguments, nullptr);
				c->CSSetShader(device.shadeArguments.Get(), nullptr, 0);
				c->Dispatch(1, 1, 1);
				c->CSSetUnorderedAccessViews(5, 1, noArguments, nullptr);
				c->CSSetShader(device.shadeRest.Get(), nullptr, 0);
				c->DispatchIndirect(arguments.Get(), 0);
			}
			c->CSSetShader(device.shade.Get(), nullptr, 0);
			c->Dispatch((shading.pointCount + 63) / 64, 1, 1);
			c->Flush();
			// the rest of the time is the game's
			if (share < 1.0f)
			{
				c->End(device.done.Get());
				BOOL finished = FALSE;
				while (c->GetData(device.done.Get(), &finished, sizeof(finished), 0) == S_FALSE)
					SwitchToThread();
				auto took = std::chrono::steady_clock::now() - started;
				std::this_thread::sleep_for(std::chrono::duration_cast<std::chrono::microseconds>(took * ((1.0f - share) / share)));
			}
		}
		auto take = [&](ID3D11Buffer* staging, ID3D11Buffer* from, std::span<ShadeLight> into) {
			c->CopyResource(staging, from);
			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(c->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
				return false;
			std::memcpy(into.data(), mapped.pData, std::min(into.size(), points.size()) * sizeof(ShadeLight));
			c->Unmap(staging, 0);
			return true;
		};
		bool read = take(readback.Get(), lit.Get(), out) && (!split || take(apartReadback.Get(), apart.Get(), soft));
		ID3D11ShaderResourceView* noViews[11] = {};
		ID3D11UnorderedAccessView* noUavs[7] = {};
		c->CSSetShaderResources(0, 11, noViews);
		c->CSSetUnorderedAccessViews(0, 7, noUavs, nullptr);
		return read;
	}
}
