#include "gmx/gpu/ray_tracer.h"

#include "gmx/gpu/bvh.h"
#include "gmx/log.h"

#include <Windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <algorithm>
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

StructuredBuffer<Node> nodes : register(t0);
StructuredBuffer<Triangle> triangles : register(t1);
StructuredBuffer<Ray> rays : register(t2);
RWStructuredBuffer<uint2> hits : register(u0);

cbuffer Batch : register(b0)
{
	uint rayCount;
	uint propsFrom;
	uint first;
	uint unused;
};

[numthreads(64, 1, 1)]
void Trace(uint3 id : SV_DispatchThreadID)
{
	uint at = first + id.x;
	if (id.x >= rayCount)
		return;
	Ray ray = rays[at];
	float3 inverse = 1.0 / ray.direction;
	uint skip = ray.props != 0 ? 0xffffffff : propsFrom;
	float reach = ray.maxDistance;
	uint hit = 0xffffffff;
	uint stack[64];
	int top = 0;
	stack[top++] = 0;
	[loop] while (top > 0)
	{
		Node node = nodes[stack[--top]];
		float3 a = (node.low - ray.origin) * inverse;
		float3 b = (node.high - ray.origin) * inverse;
		float3 near = min(a, b);
		float3 far = max(a, b);
		float entry = max(max(near.x, near.y), max(near.z, 0.0));
		float leave = min(min(far.x, far.y), min(far.z, reach));
		if (entry > leave)
			continue;
		if (node.count == 0)
		{
			stack[top++] = node.first;
			stack[top++] = node.first + 1;
			continue;
		}
		for (uint i = node.first; i < node.first + node.count; ++i)
		{
			Triangle t = triangles[i];
			if (t.index >= skip)
				continue;
			float3 p = cross(ray.direction, t.ac);
			float det = dot(t.ab, p);
			if (det == 0.0)
				continue;
			float inv = 1.0 / det;
			float3 s = ray.origin - t.a;
			float u = dot(s, p) * inv;
			if (u < 0.0 || u > 1.0)
				continue;
			float3 q = cross(s, t.ab);
			float v = dot(ray.direction, q) * inv;
			if (v < 0.0 || u + v > 1.0)
				continue;
			float d = dot(t.ac, q) * inv;
			if (d > 0.0 && d < reach)
			{
				reach = d;
				hit = t.index;
#ifdef ANY_HIT
				top = 0;
				break;
#endif
			}
		}
	}
	hits[at] = uint2(asuint(reach), hit);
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
			std::uint32_t unused = 0;
		};

		struct Device
		{
			std::mutex mutex;
			ComPtr<ID3D11Device> device;
			ComPtr<ID3D11DeviceContext> context;
			ComPtr<ID3D11ComputeShader> closest;
			ComPtr<ID3D11ComputeShader> any;
			ComPtr<ID3D11Buffer> constants;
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

		std::optional<ComPtr<ID3D11ComputeShader>> Compile(Device& device, CompileFn compile, bool any)
		{
			D3D_SHADER_MACRO defines[] = {{"ANY_HIT", "1"}, {nullptr, nullptr}};
			ComPtr<ID3DBlob> code, errors;
			if (FAILED(compile(TraceShader, std::strlen(TraceShader), "gmx_trace", any ? defines : nullptr, nullptr, "Trace", "cs_5_0",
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
			auto closest = Compile(*device, compile, false);
			auto any = closest ? Compile(*device, compile, true) : std::nullopt;
			if (!closest || !any)
			{
				device->device.Reset();
				return device.release();
			}
			device->closest = *closest;
			device->any = *any;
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
			if (!device->constants || !device->raysView || !device->hitsView || !device->readback)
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
		std::uint32_t propsFrom = UINT32_MAX;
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

	std::unique_ptr<RayTracer> RayTracer::Make(std::span<const math::Vector3f> corners, std::size_t propsFrom)
	{
		auto& device = Shared();
		if (!device.device)
			return nullptr;
		auto bvh = BuildBvh(corners);
		auto buffers = std::make_unique<Buffers>();
		buffers->propsFrom = static_cast<std::uint32_t>(std::min<std::size_t>(propsFrom, UINT32_MAX));
		buffers->empty = bvh.nodes.empty();
		if (!buffers->empty)
		{
			std::lock_guard lock(device.mutex);
			auto* d = device.device.Get();
			buffers->nodes = StructuredBuffer(d, sizeof(BvhNode), static_cast<UINT>(bvh.nodes.size()), D3D11_BIND_SHADER_RESOURCE, bvh.nodes.data(),
				D3D11_USAGE_IMMUTABLE);
			buffers->nodesView = ViewOf(d, buffers->nodes.Get(), static_cast<UINT>(bvh.nodes.size()));
			buffers->triangles = StructuredBuffer(d, sizeof(BvhTriangle), static_cast<UINT>(bvh.triangles.size()), D3D11_BIND_SHADER_RESOURCE,
				bvh.triangles.data(), D3D11_USAGE_IMMUTABLE);
			buffers->trianglesView = ViewOf(d, buffers->triangles.Get(), static_cast<UINT>(bvh.triangles.size()));
			if (!buffers->nodesView || !buffers->trianglesView)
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
				BatchConstants batch{static_cast<std::uint32_t>(std::min(DispatchRays, count - at)), buffers_->propsFrom, static_cast<std::uint32_t>(at), 0};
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
}
