#pragma once

#include "gmx/patching/patch.h"

#include <cstdint>
#include <expected>
#include <string>

// The game runs its own server (singleplayer, listen) on its main thread, between client work that's relative to the
// client's frame (engine/double_queries.h). What the engine has the server do runs in a ServerScope: each server
// frame (its network input, usercmds, GameFrame and what it sends), and the level's start and end

namespace gmx::server
{
	struct ServerScopeSites
	{
		/// SV_Frame(bool finalTick), called from _Host_RunFrame_Server
		std::uintptr_t serverFrame = 0;

		static std::expected<ServerScopeSites, std::string> Locate(const ModuleImage& engine);
	};

	class ServerFramePatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "engine server frame scope"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};

	/// CServerGameDLL::LevelInit, ServerActivate and LevelShutdown
	class ServerLevelPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server level scope"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
