#include "gmx/server/transmit_patch.h"

#include "gmx/engine/map_bounds.h"
#include "gmx/engine/partition_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/server/server_binary.h"
#include "gmx/server/transmit_sites.h"

#include <cstring>
#include <optional>
#include <vector>

namespace gmx::server
{
	namespace
	{
		using CheckTransmitFn = void (*)(void* self, std::byte* info, const unsigned short* indices, int count);
		using IsInPvsFn = bool (*)(std::byte* property, std::byte* info);

		struct State
		{
			std::ptrdiff_t absOrigin = 0;
			// the game's layout (transmit_sites.h)
			std::ptrdiff_t infoClient = 0;
			std::ptrdiff_t pvsCenter = 0;
			std::ptrdiff_t edictUnknown = 0;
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
			return engine::InOpenSpace({point[0], point[1], point[2]});
		}

		/// The client's player, out of the map
		bool ViewerOutside(const std::byte* info)
		{
			const auto& state = Current();
			std::byte* edict;
			std::memcpy(&edict, info + state.infoClient, sizeof(edict));
			if (!edict)
				return false;
			std::byte* player;
			std::memcpy(&player, edict + state.edictUnknown, sizeof(player));
			return player && Outside(reinterpret_cast<const float*>(player + state.absOrigin));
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
			const auto& state = Current();
			if (state.isInPvs(property, info))
				return true;
			if (info == checking && viewerOutside)
				return true;
			return Outside(reinterpret_cast<const float*>(property + state.pvsCenter));
		}
	}

	std::expected<TransmitSites, std::string> TransmitSites::Locate(const ModuleImage& image)
	{
		auto checkTransmit = sites::CheckTransmit.Resolve(image);
		if (!checkTransmit)
			return std::unexpected(checkTransmit.error());
		auto isInPvs = sites::IsInPvs.Resolve(image);
		if (!isInPvs)
			return std::unexpected(isInPvs.error());
		return TransmitSites{.checkTransmit = checkTransmit->Address(), .isInPvs = isInPvs->Address()};
	}

	std::expected<void, std::string> TransmitPatch::Apply(const ModuleImage& image)
	{
		auto found = TransmitSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto binary = ServerBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto infoClient = sites::InfoClient.Get();
		auto pvsCenter = sites::PvsCenter.Get();
		auto edictUnknown = sites::EdictUnknown.Get();
		if (!infoClient || !pvsCenter || !edictUnknown)
			return std::unexpected(!infoClient ? infoClient.error() : !pvsCenter ? pvsCenter.error() : edictUnknown.error());
		auto& state = Current();
		state.absOrigin = binary->absOriginOffset;
		state.infoClient = *infoClient;
		state.pvsCenter = *pvsCenter;
		state.edictUnknown = *edictUnknown;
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
		if (auto hooked = hook(found->isInPvs, reinterpret_cast<void*>(&IsInPvsHook), reinterpret_cast<void**>(&state.isInPvs)); !hooked)
			return hooked;
		return hook(found->checkTransmit, reinterpret_cast<void*>(&CheckTransmitHook), reinterpret_cast<void**>(&state.checkTransmit));
	}
}
