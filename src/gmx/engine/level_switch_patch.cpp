#include "gmx/engine/level_switch_patch.h"

#include "gmx/activation.h"
#include "gmx/engine/bsp_header.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/handshake_patch.h"
#include "gmx/engine/level_switch_sites.h"
#include "gmx/engine/map_files_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/module.h"
#include "gmx/platform/process.h"
#include "gmx/platform/rtti.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include "gmxmaplib.h"

namespace gmx::engine
{
	namespace
	{
		/// IBaseFileSystem::Seek's FILESYSTEM_SEEK_HEAD
		constexpr int SeekHead = 0;
		using ReadFn = int (*)(void* self, void* output, int size, void* file);
		/// Seek(file, position, seekType): the position is 64-bit
		using SeekFn = void (*)(void* self, void* file, std::int64_t position, int seekType);
		using OpenFn = void* (*)(void* self, const char* name, const char* options, const char* pathId);
		using CloseFn = void (*)(void* self, void* file);

		using SpawnServerFn = bool (*)(void* self, const char* mapName, const char* mapFile, const char* startSpot);
		using SendNetMsgFn = bool (*)(void* client, void* message, bool forceReliable);
		using IsLoopbackFn = bool (*)(void* channel);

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
			return GameBaseFileSystem();
		}

		std::optional<MapFormat> FormatOfMap(const char* map)
		{
			auto* files = FileSystem();
			if (!files)
				return std::nullopt;
			const auto& slots = Current().sites;
			auto path = std::format("maps/{}.bsp", map);
			RawMapFiles raw;
			auto* file = Slot<OpenFn>(files, slots.openSlot)(files, path.c_str(), "rb", "GAME");
			if (!file)
				return std::nullopt;
			std::vector<std::uint8_t> start(sizeof(gmxmap::StockHeader));
			int got = Slot<ReadFn>(files, slots.readSlot)(files, start.data(), static_cast<int>(start.size()), file);
			if (got < 8)
			{
				Slot<CloseFn>(files, slots.closeSlot)(files, file);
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
				Slot<SeekFn>(files, slots.seekSlot)(files, file, static_cast<std::int64_t>(gameAt), SeekHead);
				auto size = static_cast<int>(probe - gameAt);
				if (probe > gameAt && Slot<ReadFn>(files, slots.readSlot)(files, start.data() + gameAt, size, file) == size &&
					gmxmap::HasDirectory(start.data(), start.size()))
					format = MapFormat::Gmx;
			}
			Slot<CloseFn>(files, slots.closeSlot)(files, file);
			return format;
		}

		/// Every remote client runs retry. The game's own client, on loopback, never goes through the handshake
		int AskToReconnect()
		{
			const auto& found = Current().sites;
			auto* clients = ReadAt<std::byte**>(found.clients);
			int count = ReadAt<int>(found.clientCount);
			int asked = 0;
			for (int i = 0; i < count && clients; ++i)
			{
				auto* client = clients[i];
				auto* channel = client ? ReadAt<void*>(reinterpret_cast<std::uintptr_t>(client) + found.netChannelOffset) : nullptr;
				if (!channel || Slot<IsLoopbackFn>(channel, found.isLoopbackSlot)(channel))
					continue;
				StringCmd retry{reinterpret_cast<const void*>(found.stringCmdVTable), true, nullptr, nullptr, "retry"};
				auto* asClient = client + found.clientInterfaceOffset;
				auto send = *reinterpret_cast<SendNetMsgFn*>(*reinterpret_cast<std::byte**>(asClient) + found.sendNetMsgOffset);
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
			// the game's own server: its client is on it, whatever it was on before
			if (!platform::IsDedicatedServer())
				HostLevel(GmxActive());
			ServerScope scope;
			return state.original(self, mapName, mapFile, startSpot);
		}
	}

	namespace
	{
		/// A field of sv: its address taken directly (MSVC), or sv's address plus the field's offset (GCC)
		std::expected<std::uintptr_t, std::string> ServerField(const Found& found, std::string_view direct, std::string_view offset)
		{
			if (auto address = found.Capture<std::uintptr_t>(direct))
				return address;
			auto server = found.Capture<std::uintptr_t>("server");
			auto at = found.Capture<std::ptrdiff_t>(offset);
			if (!server || !at)
				return std::unexpected(!server ? server.error() : at.error());
			return *server + *at;
		}
	}

	std::expected<LevelSwitchSites, std::string> LevelSwitchSites::Locate(const ModuleImage& image)
	{
		LevelSwitchSites found;
		auto spawn = sites::SpawnServer.Resolve(image);
		if (!spawn)
			return std::unexpected(spawn.error());
		found.spawnServer = spawn->Address();

		auto netInfo = sites::PlayerNetInfo.Resolve(image);
		if (!netInfo)
			return std::unexpected(netInfo.error());
		auto count = ServerField(*netInfo, "count", "countAt");
		auto clients = ServerField(*netInfo, "clients", "clientsAt");
		auto channel = netInfo->Capture<std::ptrdiff_t>("channel");
		if (!count || !clients || !channel)
			return std::unexpected(!count ? count.error() : !clients ? clients.error() : channel.error());
		found.clientCount = *count;
		found.clients = *clients;
		found.netChannelOffset = *channel;

		auto send = sites::ClientCommand.Resolve(image);
		if (!send)
			return std::unexpected(send.error());
		auto sendCount = ServerField(*send, "count", "countAt");
		auto sendClients = ServerField(*send, "clients", "clientsAt");
		auto stringCmd = send->Capture<std::uintptr_t>("stringCmd");
		// GCC's code takes the vtable symbol and steps into it
		if (auto into = send->Capture<std::ptrdiff_t>("stringCmdVTableAt"); stringCmd && into)
			*stringCmd += *into;
		auto clientInterface = send->Capture<std::ptrdiff_t>("interface");
		auto sendNetMsg = send->Capture<std::ptrdiff_t>("sendNetMsg");
		if (!sendCount || !sendClients || !stringCmd || !clientInterface || !sendNetMsg)
			return std::unexpected("CVEngineServer::ClientCommand: a capture is missing");
		if (*sendCount != found.clientCount || *sendClients != found.clients)
			return std::unexpected("ClientCommand and GetPlayerNetInfo don't agree on the clients");
		found.stringCmdVTable = *stringCmd;
		found.clientInterfaceOffset = *clientInterface;
		found.sendNetMsgOffset = *sendNetMsg;

		std::string missing;
		auto take = [&missing](const auto& value, auto& into) {
			if (auto got = value.Get())
				into = *got;
			else if (missing.empty())
				missing = got.error();
		};
		take(sites::IsLoopbackSlot, found.isLoopbackSlot);
		take(sites::BaseFileSystemReadSlot, found.readSlot);
		take(sites::BaseFileSystemOpenSlot, found.openSlot);
		take(sites::BaseFileSystemCloseSlot, found.closeSlot);
		take(sites::BaseFileSystemSeekSlot, found.seekSlot);
		if (!missing.empty())
			return std::unexpected(missing);
		return found;
	}

	std::expected<void, std::string> LevelSwitchPatch::Apply(const ModuleImage& image)
	{
		auto found = LevelSwitchSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto& state = Current();
		state.sites = *found;
		state.option = platform::HasLaunchOption(GmxOption);
		state.testMap = platform::LaunchOptionValue(TestMapOption);

		auto detour = Detour::Create(reinterpret_cast<void*>(found->spawnServer), reinterpret_cast<void*>(&SpawnServerHook));
		if (!detour)
			return std::unexpected(detour.error());
		state.original = detour->Original<SpawnServerFn>();
		if (auto enabled = detour->EnableAlways(); !enabled)
			return enabled;
		state.detour = std::move(*detour);
		return {};
	}
}
