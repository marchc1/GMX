#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// engine.dll's sites for the PVS outside the map (pvs_patch.h)

namespace gmx::engine::sites
{
	// CVEngineServer's vtable
	inline constexpr Site ClusterForOrigin = Site("CVEngineServer::GetClusterForOrigin")
		.InVTable("CVEngineServer")
		.WithSlot(Windows64, 11)
		.WithSlot(LinuxDev64, 11)
		.WithSignature(LinuxDev64, "55 48 89 F7 48 89 E5 E8 ?? ?? ?? ?? 5D 89 C7 E9")
		.WithSignature(Windows64, "48 83 EC 28 48 8B CA E8 ?? ?? ?? ?? 8B C8 48 83 C4 28 E9");
	inline constexpr Site PvsForCluster = Site("CVEngineServer::GetPVSForCluster")
		.InVTable("CVEngineServer")
		.WithSlot(Windows64, 12)
		.WithSlot(LinuxDev64, 12)
		.WithSignature(LinuxDev64, "55 48 89 E5 41 56 41 89 D6 41 55 41 89 F5 41 54 49 89 CC 53 E8")
		.WithSignature(Windows64, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 49 8B F1 41 8B F8 8B EA E8");
	inline constexpr Site OriginInPvs = Site("CVEngineServer::CheckOriginInPVS")
		.InVTable("CVEngineServer")
		.WithSlot(Windows64, 13)
		.WithSlot(LinuxDev64, 13)
		.WithSignature(LinuxDev64, "55 48 89 F7 48 89 E5 41 54 49 89 D4 53 89 CB E8 ?? ?? ?? ?? 89 C7 E8")
		.WithSignature(Windows64, "48 89 5C 24 08 57 48 83 EC 20 48 8B CA 41 8B D9 49 8B F8 E8");
	inline constexpr Site BoxInPvs = Site("CVEngineServer::CheckBoxInPVS")
		.InVTable("CVEngineServer")
		.WithSlot(Windows64, 14)
		.WithSlot(LinuxDev64, 14)
		.WithSignature(LinuxDev64, "55 48 89 F7 48 89 D6 48 89 CA 48 89 E5 44 89 C1 E8 ?? ?? ?? ?? 5D 85 C0 0F 95 C0 C3")
		.WithSignature(Windows64, "48 83 EC 28 49 8B C1 4D 8B D0 44 8B 4C 24 50 48 8B CA 4C 8B C0 49 8B D2 E8");

	/// Message_DetermineMulticastRecipients: straight on to SV_DetermineMulticastRecipients(usepas, origin, players)
	inline constexpr Site MulticastRecipients = Site("CVEngineServer::Message_DetermineMulticastRecipients")
		.InVTable("CVEngineServer")
		.WithSlot(Windows64, 41)
		.WithSlot(LinuxDev64, 41)
		.WithSignature(LinuxDev64, "48 89 D0 40 0F B6 FE 48 89 CA 48 89 C6 E9 {recipients:rel32}")
		.WithSignature(Windows64, "49 8B C0 0F B6 CA 48 8B D0 4D 8B C1 E9 {recipients:rel32}");
	/// CBitVec<ABSOLUTE_PLAYER_LIMIT>: its 32-bit words
	inline constexpr Value<std::size_t> PlayerWords = Value<std::size_t>("CBitVec<ABSOLUTE_PLAYER_LIMIT> words").With(Windows64, 8).With(LinuxDev64, 8);
}
