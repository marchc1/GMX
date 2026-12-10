#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// server.dll's sites for the far transmit patch (transmit_patch.h)

namespace gmx::server::sites
{
	inline constexpr Site CheckTransmit = Site("CServerGameEnts::CheckTransmit")
		.InVTable("CServerGameEnts")
		.WithSlot(Windows64, 6)
		.WithSignature(Windows64, "4C 89 44 24 18 55 56 57 41 56 41 57 48 83 EC 60")
		.WithSlot(LinuxDev64, 7)
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 4C 63 F9 41 56 49 89 D6 41 55 41 54 53 48 83 EC 48");

	/// Areas first: m_AreasNetworked, then the clusters
	inline constexpr Site IsInPvs = Site("CServerNetworkProperty::IsInPVS")
		.WithSignature(Windows64, "40 56 41 57 48 83 EC 28 8B 82 20 20 00 00 4C 8B FA")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 49 89 FC 53 48 83 EC 18 8B 86 20 20 00 00 48 89 75 C8 66 83 7F 32 00");

	/// CCheckTransmitInfo: the client's edict
	inline constexpr Value<std::ptrdiff_t> InfoClient = Value<std::ptrdiff_t>("CCheckTransmitInfo::m_pClientEnt").With(Windows64, 0x0).With(LinuxDev64, 0x0);
	/// CServerNetworkProperty's PVSInfo_t: the centre of what it touches
	inline constexpr Value<std::ptrdiff_t> PvsCenter = Value<std::ptrdiff_t>("CServerNetworkProperty: PVSInfo_t's centre").With(Windows64, 0x34).With(LinuxDev64, 0x34);
	/// edict_t: its IServerUnknown, the entity
	inline constexpr Value<std::ptrdiff_t> EdictUnknown = Value<std::ptrdiff_t>("edict_t::m_pUnk").With(Windows64, 0x10).With(LinuxDev64, 0x10);
}
