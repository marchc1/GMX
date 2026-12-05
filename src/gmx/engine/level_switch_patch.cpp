#include "gmx/engine/level_switch_patch.h"

#include "gmx/activation.h"
#include "gmx/engine/bsp_header.h"
#include "gmx/engine/map_files_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/process.h"
#include "gmx/platform/rtti.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <vector>
#include <windows.h>

#include "gmxmaplib.h"

namespace gmx::engine
{
	namespace
	{
		// CGameServer::SpawnServer(mapName, mapFile, startSpot)
		constexpr const char* SpawnServerPattern =
			"48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 41 54 41 55 41 56 41 57 48 8D AC 24 90 FD FF FF "
			"48 81 EC 70 03 00 00 4D 8B F0 4C 8B E2 48 8B F1";

		// CVEngineServer::GetPlayerNetInfo: sv.m_Clients[index - 1]->m_NetChannel, the index checked against the count twice
		constexpr int PlayerNetInfoSlot = 20;
		constexpr const char* PlayerNetInfoPattern =
			"48 83 EC 28 83 FA 01 7C ?? 8B 05 ?? ?? ?? ?? 3B D0 7F ?? FF CA 3B D0 7C ?? 48 8D 0D ?? ?? ?? ?? FF 15 ?? ?? ?? ?? "
			"33 C0 48 8B 80 ?? ?? ?? ?? 48 83 C4 28 C3 48 8B 05 ?? ?? ?? ?? 48 8B 04 D0 48 8B 80 ?? ?? ?? ?? 48 83 C4 28 C3";
		constexpr std::size_t PlayerNetInfoCount = 11;
		constexpr std::size_t PlayerNetInfoClients = 55;
		constexpr std::size_t PlayerNetInfoChannel = 66;

		// CVEngineServer::ClientCommand, past its formatting: a NET_StringCmd on the stack, to the client's SendNetMsg
		constexpr int ClientCommandSlot = 38;
		constexpr std::size_t ClientCommandSend = 0x52;
		constexpr const char* ClientCommandPattern =
			"48 8B CB E8 ?? ?? ?? ?? 83 F8 01 7C ?? 8B 0D ?? ?? ?? ?? 3B C1 7F ?? 33 DB C6 44 24 28 01 FF C8 48 89 5C 24 30 "
			"48 89 7C 24 40 48 8D 15 ?? ?? ?? ?? 48 89 54 24 20 3B C1 7C ?? 48 8D 0D ?? ?? ?? ?? FF 15 ?? ?? ?? ?? EB ?? "
			"8B C8 48 8B 05 ?? ?? ?? ?? 48 8B 14 C8 48 85 D2 48 8D 42 08 48 0F 44 C3 48 8B D8 48 8B 03 48 8D 54 24 20 "
			"45 33 C0 48 8B CB FF 90";
		constexpr std::size_t ClientCommandCount = 15;
		constexpr std::size_t ClientCommandVTable = 45;
		constexpr std::size_t ClientCommandClients = 78;
		constexpr std::size_t ClientCommandInterface = 92;
		constexpr std::size_t ClientCommandSlotOffset = 116;

		// IBaseFileSystem: Read, Write, Open, Close
		constexpr std::ptrdiff_t ReadSlot = 0;
		constexpr std::ptrdiff_t OpenSlot = 2;
		constexpr std::ptrdiff_t CloseSlot = 3;
		/// Seek(file, position, FILESYSTEM_SEEK_HEAD)
		constexpr std::ptrdiff_t SeekSlot = 4;
		constexpr int SeekHead = 0;
		using ReadFn = int (*)(void* self, void* output, int size, void* file);
		using SeekFn = void (*)(void* self, void* file, int position, int seekType);
		using OpenFn = void* (*)(void* self, const char* name, const char* options, const char* pathId);
		using CloseFn = void (*)(void* self, void* file);
		using CreateInterfaceFn = void* (*)(const char* name, int* code);

		using SpawnServerFn = bool (*)(void* self, const char* mapName, const char* mapFile, const char* startSpot);
		using SendNetMsgFn = bool (*)(void* client, void* message, bool forceReliable);

		/// NET_StringCmd, as ClientCommand lays it out
		struct StringCmd
		{
			const void* vtable;
			bool reliable;
			void* netChannel;
			void* handler;
			const char* command;
		};

		struct State
		{
			LevelSwitchSites sites;
			std::optional<Detour> detour;
			SpawnServerFn original = nullptr;
			bool option = false;
			std::optional<std::string> testMap;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		template <class Fn>
		Fn Slot(void* object, std::ptrdiff_t slot)
		{
			return reinterpret_cast<Fn>((*static_cast<void***>(object))[slot]);
		}

		void* FileSystem()
		{
			auto module = GetModuleHandleW(L"filesystem_stdio.dll");
			if (!module)
				return nullptr;
			auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(module, "CreateInterface"));
			return create ? create("VBaseFileSystem011", nullptr) : nullptr;
		}

		std::optional<MapFormat> FormatOfMap(const char* map)
		{
			auto* files = FileSystem();
			if (!files)
				return std::nullopt;
			auto path = std::format("maps/{}.bsp", map);
			RawMapFiles raw;
			auto* file = Slot<OpenFn>(files, OpenSlot)(files, path.c_str(), "rb", "GAME");
			if (!file)
				return std::nullopt;
			std::vector<std::uint8_t> start(sizeof(gmxmap::StockHeader));
			int got = Slot<ReadFn>(files, ReadSlot)(files, start.data(), static_cast<int>(start.size()), file);
			if (got < 8)
			{
				Slot<CloseFn>(files, CloseSlot)(files, file);
				return MapFormat::NotBsp;
			}
			auto format = MapFormatOf({reinterpret_cast<const std::byte*>(start.data()), 8});
			// a GMX map is a stock one with a GMX directory in its game lump
			auto probe = got == static_cast<int>(start.size()) ? gmxmap::DirectoryProbeSize(start.data(), start.size()) : 0;
			if (format == MapFormat::Stock && probe > start.size())
			{
				gmxmap::StockHeader header;
				std::memcpy(&header, start.data(), sizeof(header));
				auto gameAt = static_cast<std::size_t>(header.lumps[gmxmap::StockGameLump].offset);
				start.resize(std::max(probe, gameAt));
				Slot<SeekFn>(files, SeekSlot)(files, file, static_cast<int>(gameAt), SeekHead);
				auto size = static_cast<int>(probe - gameAt);
				if (probe > gameAt && Slot<ReadFn>(files, ReadSlot)(files, start.data() + gameAt, size, file) == size &&
					gmxmap::HasDirectory(start.data(), start.size()))
					format = MapFormat::Gmx;
			}
			Slot<CloseFn>(files, CloseSlot)(files, file);
			return format;
		}

		/// Every client with a connection runs retry
		int AskToReconnect()
		{
			const auto& sites = Current().sites;
			auto* clients = ReadAt<std::byte**>(sites.clients);
			int count = ReadAt<int>(sites.clientCount);
			int asked = 0;
			for (int i = 0; i < count && clients; ++i)
			{
				auto* client = clients[i];
				if (!client || !ReadAt<void*>(reinterpret_cast<std::uintptr_t>(client) + sites.netChannelOffset))
					continue;
				StringCmd retry{reinterpret_cast<const void*>(sites.stringCmdVTable), true, nullptr, nullptr, "retry"};
				auto* asClient = client + sites.clientInterfaceOffset;
				auto send = *reinterpret_cast<SendNetMsgFn*>(*reinterpret_cast<std::byte**>(asClient) + sites.sendNetMsgOffset);
				send(asClient, &retry, false);
				++asked;
			}
			return asked;
		}

		bool SpawnServerHook(void* self, const char* mapName, const char* mapFile, const char* startSpot)
		{
			auto& state = Current();
			std::string map = mapName ? mapName : "";
			auto format = mapName ? FormatOfMap(mapName) : std::nullopt;
			bool gmxMap = format == MapFormat::Gmx || (state.testMap && *state.testMap == map);

			bool on = state.option || gmxMap;
			std::string why = state.option ? std::string(GmxOption) : gmxMap ? "a GMX map" : "a stock map";
			Log::Info("level {}: GMX {} ({})", map, on ? "on" : "off", why);
			if (on != GmxActive())
			{
				int asked = AskToReconnect();
				if (asked)
					Log::Info("level {}: asked {} client(s) to connect again", map, asked);
				SetGmxActive(on);
			}
			return state.original(self, mapName, mapFile, startSpot);
		}
	}

	std::expected<LevelSwitchSites, std::string> LevelSwitchSites::Locate(const ModuleImage& image)
	{
		LevelSwitchSites sites;
		auto spawn = Signature::Parse(SpawnServerPattern);
		if (!spawn)
			return std::unexpected(spawn.error());
		auto found = spawn->FindUnique(image.code);
		if (!found)
			return std::unexpected(std::format("CGameServer::SpawnServer: {}", found.error()));
		sites.spawnServer = reinterpret_cast<std::uintptr_t>(image.code.data()) + *found;

		auto vtable = platform::FindVTable(image, "CVEngineServer");
		if (!vtable)
			return std::unexpected(vtable.error());

		auto netInfo = (*vtable)[PlayerNetInfoSlot];
		auto netInfoPattern = Signature::Parse(PlayerNetInfoPattern);
		if (!netInfoPattern || !netInfoPattern->MatchesStartOf({reinterpret_cast<const std::byte*>(netInfo), netInfoPattern->Size()}))
			return std::unexpected("CVEngineServer::GetPlayerNetInfo doesn't look as expected");
		sites.clientCount = RelativeTarget(netInfo + PlayerNetInfoCount);
		sites.clients = RelativeTarget(netInfo + PlayerNetInfoClients);
		sites.netChannelOffset = ReadAt<std::int32_t>(netInfo + PlayerNetInfoChannel);

		auto send = (*vtable)[ClientCommandSlot] + ClientCommandSend;
		auto sendPattern = Signature::Parse(ClientCommandPattern);
		if (!sendPattern || !sendPattern->MatchesStartOf({reinterpret_cast<const std::byte*>(send), sendPattern->Size()}))
			return std::unexpected("CVEngineServer::ClientCommand doesn't look as expected");
		if (RelativeTarget(send + ClientCommandCount) != sites.clientCount || RelativeTarget(send + ClientCommandClients) != sites.clients)
			return std::unexpected("ClientCommand and GetPlayerNetInfo don't agree on the clients");
		sites.stringCmdVTable = RelativeTarget(send + ClientCommandVTable);
		sites.clientInterfaceOffset = ReadAt<std::int8_t>(send + ClientCommandInterface);
		sites.sendNetMsgOffset = ReadAt<std::int32_t>(send + ClientCommandSlotOffset);
		return sites;
	}

	std::expected<void, std::string> LevelSwitchPatch::Apply(const ModuleImage& image)
	{
		auto sites = LevelSwitchSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto& state = Current();
		state.sites = *sites;
		state.option = platform::HasLaunchOption(GmxOption);
		state.testMap = platform::LaunchOptionValue(TestMapOption);

		auto detour = Detour::Create(reinterpret_cast<void*>(sites->spawnServer), reinterpret_cast<void*>(&SpawnServerHook));
		if (!detour)
			return std::unexpected(detour.error());
		state.original = detour->Original<SpawnServerFn>();
		if (auto enabled = detour->EnableAlways(); !enabled)
			return enabled;
		state.detour = std::move(*detour);
		return {};
	}
}
