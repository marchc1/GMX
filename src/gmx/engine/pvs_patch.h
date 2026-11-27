#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// The engine's PVS comes from the map's BSP. Outside the map there's nothing to block a view, but stock puts every
// point out there in solid, which sees nothing and is seen by nothing. AI looks for a player in its PVS to decide
// how often to think, so far NPCs would think less often than near ones.
// Outside the map's bounds is open space: in the world, a point or box there in every PVS, and a cluster asked for
// from out there sees everything.
// In a query frame the points given are relative to it, and go to the BSP as world.
// Sounds and temp entities go to whoever's PAS or PVS holds where they're played: from outside the map, everyone.
// Which entities go to which client is server/transmit_patch.h

namespace gmx::engine
{
	struct PvsSites
	{
		/// CVEngineServer::GetClusterForOrigin, GetPVSForCluster, CheckOriginInPVS, CheckBoxInPVS
		std::uintptr_t clusterForOrigin = 0;
		std::uintptr_t pvsForCluster = 0;
		std::uintptr_t originInPvs = 0;
		std::uintptr_t boxInPvs = 0;
		/// SV_DetermineMulticastRecipients, behind CVEngineServer::Message_DetermineMulticastRecipients
		std::uintptr_t recipients = 0;

		static std::expected<PvsSites, std::string> Locate(const ModuleImage& image);
	};

	class PvsPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "engine pvs outside the map"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
