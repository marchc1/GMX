#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>

// Which entities a client is sent goes by PVS: the clusters an entity touches against the clusters the client's view
// can see. Outside the map there are no clusters, so stock sends nothing far out and nothing to a far player.
// Outside the map's bounds is open space here as in engine/pvs_patch.h: an entity out there is in every client's
// PVS, and a client whose player is out there sees everything. Inside the map it's stock

namespace gmx::server
{
	struct TransmitSites
	{
		/// CServerGameEnts::CheckTransmit
		std::uintptr_t checkTransmit = 0;
		/// CServerNetworkProperty::IsInPVS(const CCheckTransmitInfo*)
		std::uintptr_t isInPvs = 0;

		static std::expected<TransmitSites, std::string> Locate(const ModuleImage& image);
	};

	class TransmitPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server far transmit"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
