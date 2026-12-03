#include "gmx/world/ray_scene.h"

// its ray and hit structs are aligned on purpose
#pragma warning(push)
#pragma warning(disable : 4324)
#include <embree4/rtcore.h>
#pragma warning(pop)

#include <algorithm>
#include <format>
#include <limits>
#include <thread>
#include <utility>

#include <windows.h>

namespace gmx::world
{
	bool RayTracingAvailable()
	{
		// delay-loaded: a missing DLL would only show up as an exception at the first call
		static const bool loaded = LoadLibraryW(L"embree4.dll") != nullptr;
		return loaded;
	}

	namespace
	{
		/// One for the process. Its own threads only build scenes, half the CPU's
		RTCDevice Device()
		{
			static RTCDevice device = [] {
				auto config = std::format("threads={}", std::max(2u, std::thread::hardware_concurrency() / 2));
				return rtcNewDevice(config.c_str());
			}();
			return device;
		}

		RTCRay RayOf(const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance)
		{
			RTCRay ray{};
			ray.org_x = origin.x;
			ray.org_y = origin.y;
			ray.org_z = origin.z;
			ray.dir_x = direction.x;
			ray.dir_y = direction.y;
			ray.dir_z = direction.z;
			ray.tnear = 0.0f;
			ray.tfar = maxDistance;
			ray.mask = std::numeric_limits<unsigned>::max();
			return ray;
		}
	}

	namespace
	{
		constexpr unsigned SolidMask = 1;
		constexpr unsigned PropMask = 2;

		/// corners' triangles from first to last as one geometry
		void Attach(RTCDevice device, RTCScene scene, std::span<const math::Vector3f> corners, std::size_t first, std::size_t last,
			unsigned mask)
		{
			auto count = last - first;
			auto geometry = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_TRIANGLE);
			auto* vertices = static_cast<float*>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT3,
				3 * sizeof(float), count * 3));
			auto* indices = static_cast<unsigned*>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3,
				3 * sizeof(unsigned), count));
			for (std::size_t i = 0; i < count * 3; ++i)
			{
				const auto& corner = corners[first * 3 + i];
				vertices[i * 3] = corner.x;
				vertices[i * 3 + 1] = corner.y;
				vertices[i * 3 + 2] = corner.z;
				indices[i] = static_cast<unsigned>(i);
			}
			rtcSetGeometryMask(geometry, mask);
			rtcCommitGeometry(geometry);
			rtcAttachGeometry(scene, geometry);
			rtcReleaseGeometry(geometry);
		}
	}

	RayScene::RayScene(std::span<const math::Vector3f> corners, std::size_t propsFrom)
		: triangles_(corners.size() / 3), propsFrom_(std::min(propsFrom, corners.size() / 3))
	{
		if (!RayTracingAvailable())
			return;
		auto device = Device();
		if (!device || triangles_ == 0)
			return;
		auto make = [&](bool props) {
			auto scene = rtcNewScene(device);
			// chunks are lit soon after they're made, with few rays each: a quick build over the fastest rays
			rtcSetSceneBuildQuality(scene, RTC_BUILD_QUALITY_MEDIUM);
			// the solid triangles are geometry 0, the props 1
			if (propsFrom_ > 0)
				Attach(device, scene, corners, 0, propsFrom_, SolidMask);
			if (props && propsFrom_ < triangles_)
				Attach(device, scene, corners, propsFrom_, triangles_, PropMask);
			rtcCommitScene(scene);
			return scene;
		};
		scene_ = make(true);
		if (propsFrom_ < triangles_ && !rtcGetDeviceProperty(device, RTC_DEVICE_PROPERTY_RAY_MASK_SUPPORTED))
			solid_ = make(false);
	}

	RayScene::~RayScene()
	{
		if (scene_)
			rtcReleaseScene(scene_);
		if (solid_)
			rtcReleaseScene(solid_);
	}

	RayScene::RayScene(RayScene&& other) noexcept
		: scene_(std::exchange(other.scene_, nullptr)), solid_(std::exchange(other.solid_, nullptr)),
		  triangles_(std::exchange(other.triangles_, 0)), propsFrom_(std::exchange(other.propsFrom_, SIZE_MAX))
	{
	}

	RayScene& RayScene::operator=(RayScene&& other) noexcept
	{
		if (this != &other)
		{
			if (scene_)
				rtcReleaseScene(scene_);
			if (solid_)
				rtcReleaseScene(solid_);
			scene_ = std::exchange(other.scene_, nullptr);
			solid_ = std::exchange(other.solid_, nullptr);
			triangles_ = std::exchange(other.triangles_, 0);
			propsFrom_ = std::exchange(other.propsFrom_, SIZE_MAX);
		}
		return *this;
	}

	bool RayScene::Occluded(const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance, bool props) const
	{
		if (!scene_)
			return false;
		auto ray = RayOf(origin, direction, maxDistance);
		auto* scene = scene_;
		if (!props)
		{
			ray.mask = SolidMask;
			if (solid_)
				scene = solid_;
		}
		rtcOccluded1(scene, &ray);
		// Embree sets tfar to -inf when something's hit
		return ray.tfar < 0.0f;
	}

	std::optional<RayHit> RayScene::Closest(const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance) const
	{
		if (!scene_)
			return std::nullopt;
		RTCRayHit hit{};
		hit.ray = RayOf(origin, direction, maxDistance);
		hit.hit.geomID = RTC_INVALID_GEOMETRY_ID;
		rtcIntersect1(scene_, &hit);
		if (hit.hit.geomID == RTC_INVALID_GEOMETRY_ID)
			return std::nullopt;
		// the props' geometry is the second when there are solid triangles before it
		bool prop = propsFrom_ > 0 ? hit.hit.geomID == 1 : true;
		if (propsFrom_ >= triangles_)
			prop = false;
		return RayHit{hit.ray.tfar, prop ? static_cast<std::uint32_t>(propsFrom_) + hit.hit.primID : hit.hit.primID};
	}
}
