#include "gmx/server/server_scopes_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/server/server_scopes_sites.h"

#include <algorithm>
#include <format>
#include <optional>
#include <string_view>
#include <vector>

namespace gmx::server
{
	namespace
	{
		constexpr std::string_view HostRunFrameServerName = "_Host_RunFrame_Server";
		/// From the profiler zone's name in _Host_RunFrame_Server to its SV_Frame call
		constexpr std::size_t ServerFrameReach = 0x80;

		using ServerFrameFn = void (*)(bool finalTick);
		using LevelInitFn = bool (*)(void* self, const char* mapName, const char* mapEntities, const char* oldLevel,
			const char* landmark, bool loadGame, bool background);
		using ServerActivateFn = void (*)(void* self, void* edicts, int edictCount, int clientMax);
		using LevelShutdownFn = void (*)(void* self);

		struct State
		{
			std::vector<Detour> detours;
			ServerFrameFn serverFrame = nullptr;
			LevelInitFn levelInit = nullptr;
			ServerActivateFn serverActivate = nullptr;
			LevelShutdownFn levelShutdown = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		void ServerFrameHook(bool finalTick)
		{
			engine::ServerScope scope;
			Current().serverFrame(finalTick);
		}

		bool LevelInitHook(void* self, const char* mapName, const char* mapEntities, const char* oldLevel, const char* landmark,
			bool loadGame, bool background)
		{
			engine::ServerScope scope;
			return Current().levelInit(self, mapName, mapEntities, oldLevel, landmark, loadGame, background);
		}

		void ServerActivateHook(void* self, void* edicts, int edictCount, int clientMax)
		{
			engine::ServerScope scope;
			Current().serverActivate(self, edicts, edictCount, clientMax);
		}

		void LevelShutdownHook(void* self)
		{
			engine::ServerScope scope;
			Current().levelShutdown(self);
		}

		template <class Fn>
		std::expected<void, std::string> Hook(std::uintptr_t target, void* replacement, Fn& original)
		{
			auto detour = Detour::Create(reinterpret_cast<void*>(target), replacement);
			if (!detour)
				return std::unexpected(detour.error());
			original = detour->Original<Fn>();
			if (auto enabled = detour->Enable(); !enabled)
				return enabled;
			Current().detours.push_back(std::move(*detour));
			return {};
		}

		std::optional<std::uintptr_t> NameAddress(const ModuleImage& image, std::string_view name)
		{
			std::string_view whole(reinterpret_cast<const char*>(image.image.data()), image.image.size());
			auto needle = std::string(name) + '\0';
			auto at = whole.find(needle);
			while (at != std::string_view::npos && at > 0 && whole[at - 1] != '\0')
				at = whole.find(needle, at + 1);
			if (at == std::string_view::npos)
				return std::nullopt;
			return image.base + at;
		}
	}

	std::expected<ServerScopeSites, std::string> ServerScopeSites::Locate(const ModuleImage& engine)
	{
		auto name = NameAddress(engine, HostRunFrameServerName);
		if (!name)
			return std::unexpected(std::format("no {} name", HostRunFrameServerName));
		auto pattern = sites::ServerFrameCallPattern.Get();
		if (!pattern)
			return std::unexpected(pattern.error());
		auto call = Signature::Parse(*pattern);
		if (!call)
			return std::unexpected(call.error());

		// every `lea reg, [name]` (the multi-tick loop has its own copy), each followed by the same SV_Frame call
		const auto* code = reinterpret_cast<const std::uint8_t*>(engine.code.data());
		auto codeBase = reinterpret_cast<std::uintptr_t>(engine.code.data());
		std::optional<std::uintptr_t> serverFrame;
		for (std::size_t at = 0; at + 7 <= engine.code.size(); ++at)
		{
			if ((code[at] != 0x48 && code[at] != 0x4C) || code[at + 1] != 0x8D || (code[at + 2] & 0xC7) != 0x05 ||
				RelativeTarget(codeBase + at + 3) != *name)
				continue;
			auto reach = std::min(ServerFrameReach, engine.code.size() - at);
			auto found = call->FindAll(engine.code.subspan(at, reach));
			if (found.empty())
				return std::unexpected(std::format("no SV_Frame call after {} at {:#x}", HostRunFrameServerName, codeBase + at));
			auto called = call->Read(codeBase + at + found.front(), "serverFrame");
			if (!called)
				return std::unexpected(called.error());
			auto target = static_cast<std::uintptr_t>(*called);
			if (serverFrame && *serverFrame != target)
				return std::unexpected(std::format("{} calls SV_Frame at both {:#x} and {:#x}", HostRunFrameServerName, *serverFrame, target));
			serverFrame = target;
		}
		if (!serverFrame)
			return std::unexpected(std::format("nothing names {}", HostRunFrameServerName));
		return ServerScopeSites{.serverFrame = *serverFrame};
	}

	std::expected<void, std::string> ServerFramePatch::Apply(const ModuleImage& image)
	{
		auto found = ServerScopeSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		return Hook(found->serverFrame, reinterpret_cast<void*>(&ServerFrameHook), Current().serverFrame);
	}

	std::expected<void, std::string> ServerLevelPatch::Apply(const ModuleImage& image)
	{
		auto levelInit = sites::LevelInit.Resolve(image);
		if (!levelInit)
			return std::unexpected(levelInit.error());
		auto activate = sites::ServerActivate.Resolve(image);
		if (!activate)
			return std::unexpected(activate.error());
		auto shutdown = sites::LevelShutdown.Resolve(image);
		if (!shutdown)
			return std::unexpected(shutdown.error());

		auto& state = Current();
		if (auto hooked = Hook(levelInit->Address(), reinterpret_cast<void*>(&LevelInitHook), state.levelInit); !hooked)
			return hooked;
		if (auto hooked = Hook(activate->Address(), reinterpret_cast<void*>(&ServerActivateHook), state.serverActivate); !hooked)
			return hooked;
		return Hook(shutdown->Address(), reinterpret_cast<void*>(&LevelShutdownHook), state.levelShutdown);
	}
}
