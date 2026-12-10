#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

#include <optional>

// The float IPhysicsObject::SetPosition goes through float metres: 16 m steps at 2^33. Much of the game calls it
// with a position that only stands for a double: what GetPosition just gave back (setting only the angles), or
// the entity's own float origin (Teleport, SetAbsAngles). Far out those keep their double instead.
// SetPositionMatrix goes the same way. In a query frame (engine::QueryFrame) GetPosition, GetPositionMatrix,
// GetShadowPosition, SetPosition and SetPositionMatrix are relative to it, and so are the world points given to GetVelocityAtPoint,
// ApplyForceOffset, CalculateForceOffset and CalculateVelocityOffset.
// For the game client's objects all of these are relative to the client frame when the game calls them, and so are
// LocalToWorld's, WorldToLocal's and GetContactPoint's points, a friction snapshot's too (client_world.h)

namespace gmx::vphysics
{
	struct GamePhysicsObject;

	/// The double behind a float the game passes for this object's game data, if the float is that entity's origin
	using GameDataPosition = std::optional<math::Vector3d> (*)(void* gameData, const math::Vector3f& position);

	void SetGameDataPosition(GameDataPosition provider);

	/// Objects made in the current frame and still relative to it: the frame's position calls leave them as stock
	using FrameRelative = bool (*)(const void* object);
	void SetFrameRelative(FrameRelative test);

	/// The double behind a float position given for this object, if it's its entity's float origin or another it keeps
	std::optional<math::Vector3d> EntityOriginBehind(GamePhysicsObject* object, const math::Vector3f& position);

	class PositionPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics position precision"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
