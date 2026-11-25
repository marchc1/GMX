#pragma once

#include "gmx/patching/patch.h"

#include <cstddef>
#include <cstdint>

// Far entities that move themselves (missiles, bolts, Lua entities on MOVETYPE_FLY) trace and step from their floats,
// 1024-unit steps at 2^33. They move and think in an entity frame at their double origin, as do grenades, whose timer
// detonates them from a trace (server/entity_frame.h).
// NOTE: NPCs and nextbots aren't framed. Their AI keeps other entities' positions as floats
// Damage taken inside a frame places the victim first, so what it does about it (breaking, exploding) is relative too

namespace gmx::server
{
	struct SimulationSites
	{
		/// CBaseEntity::PhysicsSimulate, where an entity moves by its movetype and thinks
		std::uintptr_t physicsSimulate = 0;
		/// CBaseEntity::TakeDamage(const CTakeDamageInfo&)
		std::uintptr_t takeDamage = 0;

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
