#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

#include <cstdint>
#include <optional>

// Player movement works on CMoveData's float origin: at 2^33 a player can't move off a 1024-unit step.
// Far out, a player's movement runs in a frame at its double origin: the move's origin starts at 0, every engine
// query movement makes is taken relative to the frame, and what comes back is relative to it. The new origin is
// the frame's plus where movement left it, and becomes the player's double. Footsteps it plays go back to the world

namespace gmx::server
{
	/// The frame a move is running in, for Lua that reads or sets its origin meanwhile
	std::optional<math::Vector3d> MoveFrame(const void* move);

	/// The double behind a move's float origin, outside its frame
	std::optional<math::Vector3d> MoveOrigin(const void* move);
	void SetMoveOrigin(const void* move, const math::Vector3d& origin);

	struct MovementSites
	{
		/// CGameMovement::ProcessMovement
		std::uintptr_t processMovement = 0;
		/// CMoveData::m_vecAbsOrigin
		std::ptrdiff_t moveOrigin = 0;
		/// CBasePlayer::PlayStepSound
		std::uintptr_t playStepSound = 0;

		static std::expected<MovementSites, std::string> Locate(const ModuleImage& image);
	};

	class MovementPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server far movement"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
