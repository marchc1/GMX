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

		// CPhysicsObject::GetPosition and SetPosition, the float ones
		using GetPositionFn = void (*)(void* object, float* position, float* angles);
		/// matrix3x4_t out
		using GetPositionMatrixFn = void (*)(void* object, float* matrix);
		using SetPositionMatrixFn = void (*)(void* object, const float* matrix, bool teleport);
		// HL matrix3x4_t -> IVP matrix (the origin through float metres), and an IVP matrix's rotation as a quaternion
		using HlMatrixToIvpFn = void (*)(const float* matrix, IvpMatrix* out);
		using MatrixToQuaternionFn = void (*)(IvpQuaternion* out, const IvpMatrix* matrix);
		using SetPositionFn = void (*)(void* object, const float* position, const float* angles, bool teleport);

		GetPositionFn getPosition = nullptr;
		SetPositionFn setPosition = nullptr;
		GetPositionMatrixFn getPositionMatrix = nullptr;
		/// CPhysicsObject's vtable; slot 0 is its deleting destructor on Windows, its complete object destructor on Linux
		const std::uintptr_t* objectVTable = nullptr;
		SetPositionMatrixFn setPositionMatrix = nullptr;
		HlMatrixToIvpFn hlMatrixToIvp = nullptr;
		MatrixToQuaternionFn matrixToQuaternion = nullptr;

		GetObjectMatrixFn getObjectMatrix = nullptr;
		BeamToPositionFn beamToPosition = nullptr;
		AnglesToQuaternionFn anglesToQuaternion = nullptr;
		MatrixToAnglesFn matrixToAngles = nullptr;

		// CPhysicsObject
		std::ptrdiff_t ivpObjectOffset = 0;
		/// GetGameData's field: the entity, for game objects
		std::ptrdiff_t gameDataOffset = 0;
		std::ptrdiff_t shadowControllerOffset = 0;

		// IVP_Real_Object flags, and the bit that means collisions are on
		std::ptrdiff_t ivpFlagsOffset = 0;
		std::uint32_t collisionsEnabledFlag = 0;

		/// IVP_Real_Object's core
		std::ptrdiff_t coreOffset = 0;
		/// IVP_Core: m_world_f_core_last_psi's origin, and pos_world_f_core_last_psi
		std::ptrdiff_t coreOriginOffset = 0;
		std::ptrdiff_t corePositionOffset = 0;

		// IPhysicsObject vtable byte offsets
		std::ptrdiff_t enableCollisionsSlot = 0;
		std::ptrdiff_t updateShadowSlot = 0;

		static std::expected<VPhysicsBinary, std::string> Find(const ModuleImage& image);
	};
}
