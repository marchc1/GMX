#pragma once

#include "gmx/platform/module.h"
#include "gmx/vphysics/ivp.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>

namespace gmx::vphysics
{
	/// Where things are in the shipped vphysics.dll, found by signature. Field offsets and vtable slots are
	/// read out of the matched code rather than hardcoded
	struct VPhysicsBinary
	{
		// IVP_Real_Object::get_m_world_f_object_AT
		using GetObjectMatrixFn = void (*)(void* ivpObject, IvpMatrix* out);
		// IVP_Real_Object::beam_object_to_new_position
		using BeamToPositionFn = void (*)(void* ivpObject, const IvpQuaternion* rotation, const IvpPoint* position, int optimize);
		// QAngle -> IVP quaternion
		using AnglesToQuaternionFn = void (*)(const float* angles, IvpQuaternion* out);
		// IVP matrix -> QAngle
		using MatrixToAnglesFn = void (*)(const IvpMatrix* matrix, float* angles);

		GetObjectMatrixFn getObjectMatrix = nullptr;
		BeamToPositionFn beamToPosition = nullptr;
		AnglesToQuaternionFn anglesToQuaternion = nullptr;
		MatrixToAnglesFn matrixToAngles = nullptr;

		// CPhysicsObject
		std::ptrdiff_t ivpObjectOffset = 0;
		std::ptrdiff_t shadowControllerOffset = 0;

		// IVP_Real_Object flags, and the bit that means collisions are on
		std::ptrdiff_t ivpFlagsOffset = 0;
		std::uint32_t collisionsEnabledFlag = 0;

		// IPhysicsObject vtable byte offsets
		std::ptrdiff_t enableCollisionsSlot = 0;
		std::ptrdiff_t updateShadowSlot = 0;

		static std::expected<VPhysicsBinary, std::string> Find(const ModuleImage& image);
	};
}
