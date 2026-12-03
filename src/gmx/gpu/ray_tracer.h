#pragma once

#include "gmx/math/vector.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>

// Rays traced in batches on the GPU, on a D3D11 device of GMX's own beside the game's D3D9 one: a compute shader walks a
// Bvh. Feature level 11_0, so any DirectX 11 GPU, with no ray tracing hardware. d3d11.dll and d3dcompiler_47.dll are
// loaded when first asked for. One device for the process. Calls from any thread take turns on it

namespace gmx::gpu
{
	/// False without a D3D11 device, as on a machine with no DirectX 11 GPU
	bool RayTracingAvailable();

	/// The adapter it runs on, or why there isn't one
	std::string RayTracingDevice();

	struct Ray
	{
		math::Vector3f origin;
		float maxDistance = 0.0f;
		/// A unit vector
		math::Vector3f direction;
		/// Props block it
		std::uint32_t props = 1;
	};
	static_assert(sizeof(Ray) == 32);

	inline constexpr std::uint32_t NoHit = UINT32_MAX;

	struct Hit
	{
		float distance = 0.0f;
		/// By the index it was given at. NoHit for none
		std::uint32_t triangle = NoHit;
	};
	static_assert(sizeof(Hit) == 8);

	class RayTracer
	{
	public:
		/// Three corners a triangle. The triangles from propsFrom on are props'. Null without a device
		static std::unique_ptr<RayTracer> Make(std::span<const math::Vector3f> corners, std::size_t propsFrom = SIZE_MAX);
		~RayTracer();

		RayTracer(const RayTracer&) = delete;
		RayTracer& operator=(const RayTracer&) = delete;

		/// For each ray, whether anything is hit before its max distance. False when the device is lost
		bool Occluded(std::span<const Ray> rays, std::span<std::uint8_t> out) const;
		/// For each ray, the nearest hit before its max distance. False when the device is lost
		bool Closest(std::span<const Ray> rays, std::span<Hit> out) const;

	private:
		struct Buffers;
		explicit RayTracer(std::unique_ptr<Buffers> buffers);
		bool Trace(std::span<const Ray> rays, std::span<Hit> out, bool any) const;

		std::unique_ptr<Buffers> buffers_;
	};
}
