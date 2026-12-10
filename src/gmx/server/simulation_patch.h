#pragma once

#include "gmx/patching/patch.h"

#include <cstddef>
#include <cstdint>

// Far entities that move themselves (missiles, bolts, Lua entities on MOVETYPE_FLY) trace and step from their floats,
// 1024-unit steps at 2^33. They move and think in an entity frame at their double origin, as do grenades, whose timer
// detonates them from a trace (server/entity_frame.h).
// NPCs and nextbots think in one too, with the players, NPCs and nextbots they could see placed, and what they keep
// for later (their route, where they saw their enemy) relative to it (server/stored_positions.h).
// Damage taken inside a frame places the victim first, so what it does about it (breaking, exploding) is relative too.
// Inputs go the same way: inside a frame the entity is placed in it, and a far entity's input outside one runs in a
// frame at it (an env_explosion's Explode)

namespace gmx::server
{
	struct SimulationSites
	{
		/// CBaseEntity::PhysicsSimulate, where an entity moves by its movetype and thinks
		std::uintptr_t physicsSimulate = 0;
		/// CBaseEntity::TakeDamage(const CTakeDamageInfo&)
		std::uintptr_t takeDamage = 0;
		/// CBaseEntity::AcceptInput
		std::uintptr_t acceptInput = 0;
		/// CBaseEntity::GetDataDescMap's slot
		int dataDescSlot = 0;
		/// CAI_BaseNPC::m_pEnemies
		std::ptrdiff_t enemiesOffset = 0;

		static std::expected<SimulationSites, std::string> Locate(const ModuleImage& image);
	};

	class SimulationPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server far simulation"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
