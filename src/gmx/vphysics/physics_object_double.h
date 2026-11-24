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

	/// IPhysicsObject's position calls with the position kept double end to end.
	/// The shipped wrapper rounds through float Vector both ways even though IVP stores doubles
	class PhysicsObjectDouble
	{
	public:
		explicit PhysicsObjectDouble(const VPhysicsBinary& binary) : binary_(binary) {}

		/// GetPosition: entity origin, interpolated to the environment's current time
		PoseD GetPosition(GamePhysicsObject* object) const;

		/// SetPosition: same steps as the game's, including UpdateShadow and the teleport collision reset.
		/// NOTE: UpdateShadow still takes a float position
		void SetPosition(GamePhysicsObject* object, const math::Vector3d& position, const math::Angle& angles, bool teleport) const;

	private:
		void* IvpObject(GamePhysicsObject* object) const;

		VPhysicsBinary binary_;
	};
}
