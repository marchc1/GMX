// C entry points for driving GMX from outside the game.
// Load this after vphysics.dll is in the process, then call gmx_harness_apply

#include "gmx/patches.h"
#include "gmx/platform/module.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <algorithm>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#if defined(_WIN32)
#define GMX_HARNESS_API extern "C" __declspec(dllexport)
#else
#define GMX_HARNESS_API extern "C" __attribute__((visibility("default")))
#endif

namespace
{
	void CopyText(const std::string& text, char* out, int size)
	{
		if (!out || size <= 0)
			return;
		auto length = std::min<std::size_t>(text.size(), static_cast<std::size_t>(size - 1));
		std::memcpy(out, text.data(), length);
		out[length] = '\0';
	}

	std::vector<std::string>& SkippedPatches()
	{
		static std::vector<std::string> skipped;
		return skipped;
	}

	gmx::vphysics::GamePhysicsObject* Object(void* object)
	{
		return static_cast<gmx::vphysics::GamePhysicsObject*>(object);
	}
}

/// Leaves out a patch by name, for comparing runs with and without it. Call before gmx_harness_apply
GMX_HARNESS_API void gmx_harness_skip(const char* name)
{
	SkippedPatches().emplace_back(name);
}

/// Applies every GMX patch to the modules already loaded. Returns 1 on success, or 0 and the reasons in error
GMX_HARNESS_API int gmx_harness_apply(char* error, int errorSize)
{
	static bool applied = false;
	if (applied)
		return 1;

	gmx::PatchRegistry patches;
	gmx::AddPatches(patches, gmx::Host::Dedicated);
	for (const auto& name : SkippedPatches())
		patches.Remove(name);

	std::string failures;
	gmx::platform::ForEachLoadedModule([&](const gmx::ModuleImage& image) {
		for (const auto& failure : patches.ApplyFor(image).failures)
			failures += std::format("{} on {}: {}\n", failure.patch, image.name, failure.reason);
	});

	if (!gmx::vphysics::DoublePhysicsObjects())
		failures += "vphysics.dll isn't loaded\n";

	CopyText(failures, error, errorSize);
	applied = failures.empty();
	return applied ? 1 : 0;
}

GMX_HARNESS_API int gmx_get_position(void* object, double* position, float* angles)
{
	const auto* objects = gmx::vphysics::DoublePhysicsObjects();
	if (!objects)
		return 0;

	auto pose = objects->GetPosition(Object(object));
	position[0] = pose.position.x;
	position[1] = pose.position.y;
	position[2] = pose.position.z;
	angles[0] = pose.angles.pitch;
	angles[1] = pose.angles.yaw;
	angles[2] = pose.angles.roll;
	return 1;
}

GMX_HARNESS_API int gmx_set_position(void* object, const double* position, const float* angles, int teleport)
{
	const auto* objects = gmx::vphysics::DoublePhysicsObjects();
	if (!objects)
		return 0;

	objects->SetPosition(Object(object), {position[0], position[1], position[2]}, {angles[0], angles[1], angles[2]}, teleport != 0);
	return 1;
}
