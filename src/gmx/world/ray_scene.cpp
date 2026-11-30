#include "gmx/world/ray_scene.h"

// its ray and hit structs are aligned on purpose
#pragma warning(push)
#pragma warning(disable : 4324)
#include <embree4/rtcore.h>
#pragma warning(pop)

#include <limits>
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
		/// One for the process. Its own threads only build scenes
		RTCDevice Device()
		{
			static RTCDevice device = rtcNewDevice("threads=2");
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

	RayScene::RayScene(std::span<const math::Vector3f> corners)
		: triangles_(corners.size() / 3)
	{
		if (!RayTracingAvailable())
			return;
		auto device = Device();
		if (!device || triangles_ == 0)
			return;
		scene_ = rtcNewScene(device);
		rtcSetSceneBuildQuality(scene_, RTC_BUILD_QUALITY_HIGH);
		auto geometry = rtcNewGeometry(device, RTC_GEOMETRY_TYPE_TRIANGLE);
		auto* vertices = static_cast<float*>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_VERTEX, 0, RTC_FORMAT_FLOAT3,
			3 * sizeof(float), triangles_ * 3));
		auto* indices = static_cast<unsigned*>(rtcSetNewGeometryBuffer(geometry, RTC_BUFFER_TYPE_INDEX, 0, RTC_FORMAT_UINT3,
			3 * sizeof(unsigned), triangles_));
		for (std::size_t i = 0; i < triangles_ * 3; ++i)
		{
			vertices[i * 3] = corners[i].x;
			vertices[i * 3 + 1] = corners[i].y;
			vertices[i * 3 + 2] = corners[i].z;
			indices[i] = static_cast<unsigned>(i);
		}
		rtcCommitGeometry(geometry);
		rtcAttachGeometry(scene_, geometry);
		rtcReleaseGeometry(geometry);
		rtcCommitScene(scene_);
	}

	RayScene::~RayScene()
	{
		if (scene_)
			rtcReleaseScene(scene_);
	}

	RayScene::RayScene(RayScene&& other) noexcept
		: scene_(std::exchange(other.scene_, nullptr)), triangles_(std::exchange(other.triangles_, 0))
	{
	}

	RayScene& RayScene::operator=(RayScene&& other) noexcept
	{
		if (this != &other)
		{
			if (scene_)
				rtcReleaseScene(scene_);
			scene_ = std::exchange(other.scene_, nullptr);
			triangles_ = std::exchange(other.triangles_, 0);
		}
		return *this;
	}

	bool RayScene::Occluded(const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance) const
	{
		if (!scene_)
			return false;
		auto ray = RayOf(origin, direction, maxDistance);
		rtcOccluded1(scene_, &ray);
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
		return RayHit{hit.ray.tfar, hit.hit.primID};
	}
}
