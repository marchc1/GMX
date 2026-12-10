#include "gmx/vphysics/physics_object_double.h"

#include <cstring>

#include "gmx/math/vector.h"
#include "gmx/memory/code.h"
#include "gmx/vphysics/client_world.h"

namespace gmx::vphysics
{
	namespace
	{
		template <class Fn>
		Fn VirtualAt(const void* object, std::ptrdiff_t slot)
		{
			auto vtable = *static_cast<const std::uintptr_t* const*>(object);
			return reinterpret_cast<Fn>(ReadAt<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(vtable) + slot));
		}

		template <class T>
		T FieldAt(const void* object, std::ptrdiff_t offset)
		{
			return ReadAt<T>(reinterpret_cast<std::uintptr_t>(object) + offset);
		}
	}

	RelativeCore::RelativeCore(double* origin, double* position, const IvpPoint& shift) : fields_{origin, position}
	{
		const double by[3] = {shift.x, shift.y, shift.z};
		for (int field = 0; field < 2; ++field)
		{
			for (int k = 0; k < 3; ++k)
			{
				saved_[field][k] = fields_[field][k];
				fields_[field][k] -= by[k];
			}
		}
	}

	RelativeCore::~RelativeCore()
	{
		for (int field = 0; field < 2; ++field)
		{
			for (int k = 0; k < 3; ++k)
				fields_[field][k] = saved_[field][k];
		}
	}

	RelativeCore PhysicsObjectDouble::RelativeTo(GamePhysicsObject* object, const math::Vector3d& position) const
	{
		auto core = static_cast<std::byte*>(FieldAt<void*>(IvpObject(object), binary_.coreOffset));
		return RelativeCore(reinterpret_cast<double*>(core + binary_.coreOriginOffset),
			reinterpret_cast<double*>(core + binary_.corePositionOffset), ToIvpPosition(position));
	}

	void* PhysicsObjectDouble::IvpObject(GamePhysicsObject* object) const
	{
		return FieldAt<void*>(object, binary_.ivpObjectOffset);
	}

	PoseD PhysicsObjectDouble::GetPosition(GamePhysicsObject* object) const
	{
		IvpMatrix matrix;
		binary_.getObjectMatrix(IvpObject(object), &matrix);

		PoseD pose{.position = ToHlPosition(matrix.origin)};
		binary_.matrixToAngles(&matrix, &pose.angles.pitch);
		return pose;
	}

	math::Vector3f PhysicsObjectDouble::GameGetPosition(GamePhysicsObject* object) const
	{
		float position[3];
		binary_.getPosition(object, position, nullptr);
		return {position[0], position[1], position[2]};
	}

	bool PhysicsObjectDouble::Shadowed(GamePhysicsObject* object) const
	{
		return FieldAt<void*>(object, binary_.shadowControllerOffset) != nullptr;
	}

	void PhysicsObjectDouble::SetPositionMatrix(GamePhysicsObject* object, const float* matrix, const math::Vector3d& position,
		bool teleport) const
	{
		float rotation[12];
		std::memcpy(rotation, matrix, sizeof(rotation));
		rotation[3] = rotation[7] = rotation[11] = 0.0f;
		IvpMatrix ivp;
		binary_.hlMatrixToIvp(rotation, &ivp);
		IvpQuaternion quaternion;
		binary_.matrixToQuaternion(&quaternion, &ivp);
		IvpPoint ivpPosition = ToIvpPosition(position);

		void* ivpObject = IvpObject(object);
		bool resetContacts = teleport && (FieldAt<std::uint32_t>(ivpObject, binary_.ivpFlagsOffset) & binary_.collisionsEnabledFlag);
		using EnableCollisionsFn = void (*)(GamePhysicsObject*, bool);
		auto enableCollisions = VirtualAt<EnableCollisionsFn>(object, binary_.enableCollisionsSlot);
		if (resetContacts)
			enableCollisions(object, false);
		binary_.beamToPosition(ivpObject, &quaternion, &ivpPosition, 0);
		if (resetContacts)
			enableCollisions(object, true);
	}

	void PhysicsObjectDouble::SetPosition(GamePhysicsObject* object, const math::Vector3d& position, const math::Angle& angles,
		bool teleport) const
	{
		if (FieldAt<void*>(object, binary_.shadowControllerOffset))
		{
			using UpdateShadowFn = void (*)(GamePhysicsObject*, const math::Vector3f*, const math::Angle*, bool, float);
			// a client's object's float is relative to the client frame, as its code's are
			math::Vector3f floatPosition = (position - ClientObjectFrame(object).value_or(math::Vector3d{})).ToFloat();
			VirtualAt<UpdateShadowFn>(object, binary_.updateShadowSlot)(object, &floatPosition, &angles, false, 0.0f);
		}

		IvpPoint ivpPosition = ToIvpPosition(position);
		IvpQuaternion rotation;
		binary_.anglesToQuaternion(&angles.pitch, &rotation);

		void* ivpObject = IvpObject(object);
		bool resetContacts = teleport && (FieldAt<std::uint32_t>(ivpObject, binary_.ivpFlagsOffset) & binary_.collisionsEnabledFlag);

		using EnableCollisionsFn = void (*)(GamePhysicsObject*, bool);
		auto enableCollisions = VirtualAt<EnableCollisionsFn>(object, binary_.enableCollisionsSlot);

		if (resetContacts)
			enableCollisions(object, false);

		binary_.beamToPosition(ivpObject, &rotation, &ivpPosition, 0);

		if (resetContacts)
			enableCollisions(object, true);
	}
}
