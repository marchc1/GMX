#pragma once

#include "gmx/math/vector.h"

#include <array>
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

	enum ShadePointFlags : std::uint32_t
	{
		ShadeBumped = 1,
		/// Lit by the sun and lamps alone
		ShadeHard = 2,
	};

	/// A point Shade lights, facing normal
	struct ShadePoint
	{
		math::Vector3f position;
		/// ShadePointFlags
		std::uint32_t flags = 0;
		math::Vector3f normal;
		/// Its row of Shade's lamp table
		std::uint32_t row = 0;
		/// vrad's bump basis normals, bumped points only
		std::array<math::Vector3f, 3> bump{};
		/// Turns its bounce rays, so neighbours don't share their misses
		float spin = 0.0f;
	};
	static_assert(sizeof(ShadePoint) == 72);

	/// vrad's emit_point, emit_surface or emit_spotlight
	struct ShadeLamp
	{
		math::Vector3f origin;
		std::int32_t type = 0;
		math::Vector3f intensity;
		float stopdot = 0.0f;
		math::Vector3f normal;
		float stopdot2 = 0.0f;
		float exponent = 0.0f;
		float constantAttn = 0.0f;
		float linearAttn = 0.0f;
		float quadraticAttn = 0.0f;
	};
	static_assert(sizeof(ShadeLamp) == 64);

	enum ShadeTerms : std::uint32_t
	{
		ShadeSun = 1,
		ShadeSky = 2,
		ShadeLamps = 4,
		ShadeSurfaces = 8,
	};

	struct ShadeSettings
	{
		math::Vector3f sun;
		/// The sun's spread, as SkyLight has it
		float sunSpread = 0.0f;
		/// Toward the sun, a unit vector
		math::Vector3f toSun;
		std::uint32_t sunRays = 1;
		math::Vector3f ambient;
		std::uint32_t terms = 0;
		/// Rays a point casts for light bounced off the triangles, none without
		std::uint32_t bounceRays = 0;
		/// How far off a surface rays start
		float lift = 1.0f;
		/// The share of the GPU's time it may take: it waits between batches of rays for the rest
		float share = 1.0f;
	};

	/// Light reaching a point: flat, then along its bump normals
	using ShadeLight = std::array<math::Vector3f, 4>;
	static_assert(sizeof(ShadeLight) == 48);

	class RayTracer
	{
	public:
		/// Three corners a triangle. The triangles from propsFrom on are props'. Those from shellFrom up to propsFrom are a
		/// sky shell: a ray that hits one of them first reaches the sky. Null without a device
		static std::unique_ptr<RayTracer> Make(std::span<const math::Vector3f> corners, std::size_t propsFrom = SIZE_MAX,
			std::size_t shellFrom = SIZE_MAX);
		~RayTracer();

		RayTracer(const RayTracer&) = delete;
		RayTracer& operator=(const RayTracer&) = delete;

		/// For each ray, whether anything is hit before its max distance. False when the device is lost
		bool Occluded(std::span<const Ray> rays, std::span<std::uint8_t> out) const;
		/// For each ray, the nearest hit before its max distance. False when the device is lost
		bool Closest(std::span<const Ray> rays, std::span<Hit> out) const;

		/// Each point lit as vrad lights a sample: the sun over its spread, the sky's share of dome (directions on the
		/// sphere) the point sees, the lamps its row of sees (a byte a lamp) lets it see, and one bounce off the triangles,
		/// each bringing back its bounced. In batches of a few hundred thousand rays, a thread a ray, each sent on its own so
		/// the game's frames go between them. False when the device is lost
		/// jitter spreads sun rays round its disc, as SkyLight's spread scales it. With soft, the sky and the bounce go there
		/// instead of out
		bool Shade(std::span<const ShadePoint> points, const ShadeSettings& settings, std::span<const math::Vector3f> dome,
			std::span<const math::Vector3f> jitter, std::span<const ShadeLamp> lamps, std::span<const std::uint8_t> sees,
			std::span<const math::Vector3f> bounced, std::span<ShadeLight> out, std::span<ShadeLight> soft = {}) const;

	private:
		struct Buffers;
		explicit RayTracer(std::unique_ptr<Buffers> buffers);
		bool Trace(std::span<const Ray> rays, std::span<Hit> out, bool any) const;

		std::unique_ptr<Buffers> buffers_;
	};
}
