#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// RadiusDamage finds what's in the blast, traces to each from the centre and pushes it from there, all from floats.
// Far out it runs in an entity frame at the centre with everything in reach placed (server/entity_frame.h).
// util.BlastDamage gives it the double centre. A blast the game makes itself only has a float one, and is centred on
// the inflictor's double origin or centre instead, with whatever the caller added kept.
// Sounds made for the AI in any frame are put back in the world

namespace gmx::server
{
	struct ExplosionsSites
	{
		/// ::RadiusDamage(info, vecSrc, flRadius, iClassIgnore, pEntityIgnore)
		std::uintptr_t radiusDamage = 0;
		/// CSoundEnt::InsertSound
		std::uintptr_t insertSound = 0;
		/// CBaseEntity::WorldSpaceCenter
		std::uintptr_t worldSpaceCenter = 0;

		static std::expected<ExplosionsSites, std::string> Locate(const ModuleImage& image);
	};

	class ExplosionsPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server far explosions"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
