#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// A player's physics shadow is steered and checked against the player in float: 1024-unit steps at 2^33.
// Far out, PostThinkVPhysics (where the shadow's target is worked out) and VPhysicsShadowUpdate (where the shadow
// and the player are compared, and one moved to the other) run in a frame at the player's double origin. The
// player's floats are relative to it for the call, and so is every physics position and engine query the call makes

namespace gmx::server
{
	struct PlayerPhysicsSites
	{
		/// CBasePlayer::VPhysicsShadowUpdate
		std::uintptr_t shadowUpdate = 0;
		/// CBasePlayer::PostThinkVPhysics
		std::uintptr_t postThink = 0;
		/// CBaseEntity::m_vecOrigin
		std::ptrdiff_t localOrigin = 0;
		/// CBasePlayer::m_oldOrigin
		std::ptrdiff_t oldOrigin = 0;
		/// CBasePlayer::m_vNewVPhysicsPosition, the shadow's next target
		std::ptrdiff_t physicsTarget = 0;

		static std::expected<PlayerPhysicsSites, std::string> Locate(const ModuleImage& image);
	};

	class PlayerPhysicsPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server far player physics"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
