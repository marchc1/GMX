#include "gmx/server/transmit_patch.h"

#include "gmx/engine/partition_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/server_binary.h"

#include <cstring>
#include <format>
#include <optional>
#include <vector>

namespace gmx::server
{
	namespace
	{
		// CServerGameEnts's vtable
		constexpr int CheckTransmitSlot = 6;
		constexpr const char* CheckTransmitPattern = "4C 89 44 24 18 55 56 57 41 56 41 57 48 83 EC 60";
		// areas first: m_AreasNetworked, then the clusters
		constexpr const char* IsInPvsPattern = "40 56 41 57 48 83 EC 28 8B 82 20 20 00 00 4C 8B FA";

		// CCheckTransmitInfo: the client's edict, its PVS bytes
		constexpr std::ptrdiff_t InfoClient = 0x0;
		// CServerNetworkProperty's PVSInfo_t: the centre of what it touches
		constexpr std::ptrdiff_t PvsCenter = 0x34;
		// edict_t: its IServerUnknown, the entity
		constexpr std::ptrdiff_t EdictUnknown = 0x10;

		using CheckTransmitFn = void (*)(void* self, std::byte* info, const unsigned short* indices, int count);
		using IsInPvsFn = bool (*)(std::byte* property, std::byte* info);

		struct State
		{
			std::ptrdiff_t absOrigin = 0;
			std::vector<Detour> detours;
			CheckTransmitFn checkTransmit = nullptr;
			IsInPvsFn isInPvs = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		// the client being checked, while its CheckTransmit runs
		thread_local const std::byte* checking = nullptr;
		thread_local bool viewerOutside = false;

		bool Outside(const float* point)
		{
			auto map = engine::MapBounds();
			if (!map)
				return false;
			for (int i = 0; i < 3; ++i)
			{
				if (point[i] < map->min[i] || point[i] > map->max[i])
					return true;
			}
			return false;
		}

		/// The client's player, out of the map
		bool ViewerOutside(const std::byte* info)
		{
			std::byte* edict;
			std::memcpy(&edict, info + InfoClient, sizeof(edict));
			if (!edict)
				return false;
			std::byte* player;
			std::memcpy(&player, edict + EdictUnknown, sizeof(player));
			return player && Outside(reinterpret_cast<const float*>(player + Current().absOrigin));
		}

		void CheckTransmitHook(void* self, std::byte* info, const unsigned short* indices, int count)
		{
			checking = info;
			viewerOutside = info && ViewerOutside(info);
			Current().checkTransmit(self, info, indices, count);
			checking = nullptr;
			viewerOutside = false;
		}

		bool IsInPvsHook(std::byte* property, std::byte* info)
		{
			if (Current().isInPvs(property, info))
				return true;
			if (info == checking && viewerOutside)
				return true;
			return Outside(reinterpret_cast<const float*>(property + PvsCenter));
		}
	}

	std::expected<TransmitSites, std::string> TransmitSites::Locate(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CServerGameEnts");
		if (!vtable)
			return std::unexpected(vtable.error());
		auto checkTransmit = (*vtable)[CheckTransmitSlot];
		auto checkPattern = Signature::Parse(CheckTransmitPattern);
		if (!checkPattern || !checkPattern->MatchesStartOf({reinterpret_cast<const std::byte*>(checkTransmit), 0x20}))
			return std::unexpected("CServerGameEnts::CheckTransmit doesn't look as expected");
		auto pvsPattern = Signature::Parse(IsInPvsPattern);
		if (!pvsPattern)
			return std::unexpected(pvsPattern.error());
		auto isInPvs = pvsPattern->FindUnique(image.code);
		if (!isInPvs)
			return std::unexpected(std::format("CServerNetworkProperty::IsInPVS: {}", isInPvs.error()));
		return TransmitSites{.checkTransmit = checkTransmit, .isInPvs = reinterpret_cast<std::uintptr_t>(image.code.data()) + *isInPvs};
	}

	std::expected<void, std::string> TransmitPatch::Apply(const ModuleImage& image)
	{
		auto sites = TransmitSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto binary = ServerBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto& state = Current();
		state.absOrigin = binary->absOriginOffset;
		auto hook = [&](std::uintptr_t target, void* replacement, void** original) -> std::expected<void, std::string> {
			auto detour = Detour::Create(reinterpret_cast<void*>(target), replacement);
			if (!detour)
				return std::unexpected(detour.error());
			*original = detour->Original<void*>();
			if (auto enabled = detour->Enable(); !enabled)
				return enabled;
			state.detours.push_back(std::move(*detour));
			return {};
		};
		if (auto hooked = hook(sites->isInPvs, reinterpret_cast<void*>(&IsInPvsHook), reinterpret_cast<void**>(&state.isInPvs)); !hooked)
			return hooked;
		return hook(sites->checkTransmit, reinterpret_cast<void*>(&CheckTransmitHook), reinterpret_cast<void**>(&state.checkTransmit));
	}
}
