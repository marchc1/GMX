#pragma once

#include "gmx/math/angle.h"
#include "gmx/math/vector.h"
#include "gmx/vphysics/vphysics_binary.h"

namespace gmx::vphysics
{
	/// The game's IPhysicsObject, only ever handled by pointer
	struct GamePhysicsObject;

	struct PoseD
	{
		math::Vector3d position;
		math::Angle angles;
	};

	/// Moves an object's core by -position for as long as it lives, then puts it back exactly
	class [[nodiscard]] RelativeCore
	{
	public:
		RelativeCore(double* origin, double* position, const IvpPoint& shift);
		~RelativeCore();
		RelativeCore(const RelativeCore&) = delete;
		RelativeCore& operator=(const RelativeCore&) = delete;

	private:
		double* fields_[2];
		double saved_[2][3];
	};

	/// IPhysicsObject's position calls with the position kept double end to end.
	/// The shipped wrapper rounds through float Vector both ways even though IVP stores doubles
	class PhysicsObjectDouble
	{
	public:
		explicit PhysicsObjectDouble(const VPhysicsBinary& binary) : binary_(binary) {}

		/// GetPosition: entity origin, interpolated to the environment's current time
		PoseD GetPosition(GamePhysicsObject* object) const;
		/// The float GetPosition, as the game gets it
		math::Vector3f GameGetPosition(GamePhysicsObject* object) const;

		/// SetPosition: same steps as the game's, including UpdateShadow and the teleport collision reset.
		/// NOTE: UpdateShadow still takes a float position
		void SetPosition(GamePhysicsObject* object, const math::Vector3d& position, const math::Angle& angles, bool teleport) const;

		/// SetPositionMatrix with the origin in double. The rotation goes the way stock's does.
		/// NOTE: not for shadow-controlled objects
		void SetPositionMatrix(GamePhysicsObject* object, const float* matrix, const math::Vector3d& position, bool teleport) const;

		/// Whether a shadow controller drives it
		bool Shadowed(GamePhysicsObject* object) const;

		/// Vphysics' world-position calls (ApplyForceOffset, GetVelocityAtPoint...) only ever use the position
		/// minus the core's. Given the origin while this lives, they work on position exactly
		RelativeCore RelativeTo(GamePhysicsObject* object, const math::Vector3d& position) const;

	private:
		void* IvpObject(GamePhysicsObject* object) const;

		VPhysicsBinary binary_;
	};
}
