#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>
#include <string_view>

// Where a server GMX hosts, dedicated or the game's own, decides GMX's switch (activation.h): CGameServer::SpawnServer,
// after the last level has shut down and before anything of the next one exists. On with -gmx, or when the map's
// header says it's a GMX map. It holds for the whole level.
// When it changes between levels, every remote client is told to retry, so each goes through the handshake
// again: stock clients are turned away from a GMX level, GMX clients find out which kind of level it is.
// The game's own client is on loopback and has no handshake: it's told the level's kind directly (HostLevel)

namespace gmx::engine
{
	/// A stock map taken as a GMX map, for testing: -gmx_test_map gm_construct
	inline constexpr std::string_view TestMapOption = "-gmx_test_map";

	struct LevelSwitchSites
	{
		std::uintptr_t spawnServer = 0;
		/// sv.m_Clients: its elements and count
		std::uintptr_t clients = 0;
		std::uintptr_t clientCount = 0;
		/// CBaseClient::m_NetChannel
		std::ptrdiff_t netChannelOffset = 0;
		std::uintptr_t stringCmdVTable = 0;
		/// IClient::SendNetMsg, on the IClient inside CBaseClient
		std::ptrdiff_t sendNetMsgOffset = 0;
		std::ptrdiff_t clientInterfaceOffset = 0;
		/// INetChannelInfo::IsLoopback, and IBaseFileSystem's Read, Open, Close and Seek
		int isLoopbackSlot = 0;
		int readSlot = 0;
		int openSlot = 0;
		int closeSlot = 0;
		int seekSlot = 0;

		static std::expected<LevelSwitchSites, std::string> Locate(const ModuleImage& image);
	};

	class LevelSwitchPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "engine gmx level switch"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
