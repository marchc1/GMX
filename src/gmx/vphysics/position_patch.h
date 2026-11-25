#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

#include <optional>

// The float IPhysicsObject::SetPosition goes through float metres: 16 m steps at 2^33. Much of the game calls it
// with a position that only stands for a double: what GetPosition just gave back (setting only the angles), or
// the entity's own float origin (Teleport, SetAbsAngles). Far out those keep their double instead.
// In a query frame (engine::QueryFrame) GetPosition and SetPosition are relative to it

namespace gmx::vphysics
{
	struct GamePhysicsObject;

	/// The double behind a float the game passes for this object's game data, if the float is that entity's origin
	using GameDataPosition = std::optional<math::Vector3d> (*)(void* gameData, const math::Vector3f& position);

	void SetGameDataPosition(GameDataPosition provider);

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
