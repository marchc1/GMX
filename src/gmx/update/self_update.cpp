#include "gmx/update/self_update.h"

#include "gmx/log.h"
#include "gmx/platform/module.h"
#include "gmx/platform/process.h"
#include "gmx/update/update_sites.h"
#include "update/update_files.h"

#include <format>
#include <system_error>

namespace gmx::update
{
	namespace
	{
		using CreateInterfaceFn = void* (*)(const char* name, int* code);
		using ServerCommandFn = void (*)(void* engine, const char* command);

		std::filesystem::path Directory()
		{
			return platform::ThisModulePath().parent_path();
		}
	}

	void SwapInNewUpdater()
	{
		auto next = Directory() / std::string(NewUpdaterName);
		std::error_code error;
		if (!std::filesystem::exists(next, error))
			return;
		auto current = Directory() / std::string(UpdaterName);
		std::filesystem::remove(current, error);
		std::filesystem::rename(next, current, error);
		if (error)
			Log::Error("updater: can't put the new updater in place: {}", error.message());
		else
			Log::Info("updater: the new updater is in place");
	}

	std::expected<void, std::string> StartUpdater()
	{
		auto updater = Directory() / std::string(UpdaterName);
		std::error_code error;
		if (!std::filesystem::exists(updater, error))
			return std::unexpected(std::format("there's no updater at {}", updater.string()));
		Request request;
		request.pid = platform::CurrentProcessId();
		// a dedicated server is started again by whatever started it
		request.relaunch = !platform::IsDedicatedServer();
		request.exe = platform::CurrentExe();
		request.directory = std::filesystem::current_path(error);
		request.commandLine = platform::CurrentCommandLine();
		if (auto written = WriteText(Directory() / std::string(RequestName), FormatRequest(request)); !written)
			return std::unexpected(written.error());
		if (auto started = platform::StartDetached(updater, "--update", Directory()); !started)
			return std::unexpected(std::format("can't start the updater: {}", started.error()));
		Log::Info("updater: started, the {} closes for it", platform::IsDedicatedServer() ? "server" : "game");
		return {};
	}

	std::expected<void, std::string> QuitServer()
	{
		auto slot = sites::ServerCommandSlot.Get();
		if (!slot)
			return std::unexpected(slot.error());
		auto module = platform::FindLoadedModule("engine.dll");
		auto create = module ? reinterpret_cast<CreateInterfaceFn>(platform::FindExport(*module, "CreateInterface")) : nullptr;
		auto* engine = create ? create("VEngineServer021", nullptr) : nullptr;
		if (!engine)
			return std::unexpected("no IVEngineServer");
		auto command = reinterpret_cast<ServerCommandFn>((*static_cast<void* const* const*>(engine))[*slot]);
		command(engine, "quit\n");
		return {};
	}
}
