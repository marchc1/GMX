#include "gmx/boot.h"

#include "gmx/activation.h"
#include "gmx/fatal.h"
#include "gmx/log.h"
#include "gmx/network_version.h"
#include "gmx/patches.h"
#include "gmx/patching/patch_registry.h"
#include "gmx/platform/background_window.h"
#include "gmx/platform/module_watcher.h"
#include "gmx/platform/process.h"
#include "gmx/update/self_update.h"
#include "gmx/version.h"

#include <atomic>
#include <exception>
#include <format>
#include <mutex>

namespace gmx
{
	namespace
	{
		std::mutex patchMutex;
		std::atomic<int> applied = 0;
		std::atomic<int> failed = 0;

		Host ThisHost()
		{
			return platform::IsDedicatedServer() ? Host::Dedicated : Host::Game;
		}

		PatchRegistry& Patches()
		{
			static PatchRegistry registry = [] {
				PatchRegistry patches;
				AddPatches(patches, ThisHost());
				return patches;
			}();
			return registry;
		}

		void OnModuleLoaded(const ModuleImage& image)
		{
			std::scoped_lock lock(patchMutex);

			Log::Info("module {} at {:#x}", image.name, image.base);

			auto report = Patches().ApplyFor(image);
			for (const auto& name : report.applied)
				Log::Info("patch {} applied", name);
			applied += static_cast<int>(report.applied.size());

			if (report.failures.empty())
				return;

			for (const auto& failure : report.failures)
				Log::Error("patch {} failed on {}: {}", failure.patch, image.name, failure.reason);
			failed += static_cast<int>(report.failures.size());

			if (ThisHost() == Host::Dedicated)
				Fatal(std::format("{} patch(es) failed on {}", report.failures.size(), image.name));
			// the game carries on stock where a patch didn't apply, and says so in the main menu; its own server is
			// only GMX with the whole server half
			for (const auto& failure : report.failures)
			{
				if (failure.followsSwitch)
					SetServerHalfUnavailable(std::format("patch {} failed", failure.patch));
			}
		}
	}

	BootStatus CurrentBootStatus()
	{
		return {.applied = applied.load(), .failed = failed.load()};
	}

	void Boot()
	{
		auto logPath = platform::ThisModulePath().replace_filename("gmx.log");
		Log::AddSink(std::make_unique<FileLogSink>(logPath));
		Log::AddSink(std::make_unique<DebugOutputLogSink>());

		Log::Info("GMX {} (network {}) loaded from {} into the {}", Version, NetworkVersion, platform::ThisModulePath().string(),
			ThisHost() == Host::Dedicated ? "dedicated server" : "game");

		update::SwapInNewUpdater();

		if (platform::HasLaunchOption(platform::BackgroundOption))
		{
			if (auto background = platform::KeepWindowsInBackground(); background)
				Log::Info("{}: windows stay in the background", platform::BackgroundOption);
			else
				Log::Error("{}: {}", platform::BackgroundOption, background.error());
		}

		// the game's server half waits for its own server to start a level
		bool on = ThisHost() == Host::Dedicated && platform::HasLaunchOption(GmxOption);
		StartSwitch(on);
		if (on)
			Log::Info("GMX is on ({})", GmxOption);
		else if (platform::HasLaunchOption(GmxOption))
			Log::Info("GMX is off until a level starts ({}: every level will be GMX)", GmxOption);
		else
			Log::Info("GMX is off until a GMX map loads");

		try
		{
			platform::ForEachLoadedModule(OnModuleLoaded);

			static platform::ModuleWatcher watcher(OnModuleLoaded);
		}
		catch (const std::exception& exception)
		{
			Fatal(exception.what());
		}
	}
}
