#pragma once

#include "gmx/math/vector.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <vector>

// Positions an entity keeps for later: an NPC's last position, its route, where it saw its enemy. Save/restore marks
// them FIELD_POSITION_VECTOR, since a level transition has to move them. They're found from the entity's datadesc,
// embedded objects included, and kept in double beside the game's floats. A CAI_Path's waypoints and an NPC's enemy
// memory aren't in a datadesc, and are walked by hand.
// An entity frame (server/entity_frame.h) moves them with the entity: relative while it's placed, world after.
// This is NOT thread safe: entities belong to the game thread

namespace gmx::server
{
	class StoredPositions
	{
	public:
		/// Where a placed entity's positions were, to put back after
		struct Moved
		{
			math::Vector3f* floats;
			math::Vector3f saved;
			math::Vector3f placed;
		};

		/// CBaseEntity's vtable slot for GetDataDescMap, the abs origin (frames place it themselves), and
		/// CAI_BaseNPC::m_pEnemies. Fails if the game's layouts it walks aren't known for this build
		static std::expected<void, std::string> Configure(int dataDescSlot, std::ptrdiff_t absOriginOffset, std::ptrdiff_t enemiesOffset);

		/// The entity's stored positions, relative to the origin. Unset (zero) ones stay
		static std::vector<Moved> ToFrame(std::byte* entity, const math::Vector3d& origin);
		/// Back to world, keeping a double for each the call changed
		static void ToWorld(std::byte* entity, const std::vector<Moved>& moved, const math::Vector3d& origin);
		/// An entity made in a frame: what it stored is relative to it
		static void CreatedToWorld(std::byte* entity, const math::Vector3d& origin);

		/// Lua set one of the entity's stored positions to this
		static void KeepMatching(std::byte* entity, const math::Vector3d& value);
		/// The double behind whichever of the entity's stored positions holds these floats
		static std::optional<math::Vector3d> MatchingKept(std::byte* entity, const math::Vector3f& floats);

		/// The double behind a stored position, while the float is still what was kept
		static std::optional<math::Vector3d> Kept(const math::Vector3f* floats);
	};
}
