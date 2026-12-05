#include "gmx/boot.h"

#include "gmx/activation.h"
#include "gmx/fatal.h"
#include "gmx/log.h"
#include "gmx/patches.h"
#include "gmx/patching/patch_registry.h"
#include "gmx/platform/background_window.h"
#include "gmx/platform/module_watcher.h"
#include "gmx/platform/process.h"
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
		AddHostPatchesFn hostPatches = nullptr;

		Host ThisHost()
		{
			return platform::IsDedicatedServer() ? Host::Dedicated : Host::Client;
		}

		PatchRegistry& Patches()
		{
			static PatchRegistry registry = [] {
				PatchRegistry patches;
				AddPatches(patches, ThisHost());
				if (hostPatches)
					hostPatches(patches);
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

			// the client carries on stock where a patch didn't apply, and says so in the main menu
			if (ThisHost() == Host::Dedicated)
				Fatal(std::format("{} patch(es) failed on {}", report.failures.size(), image.name));
		}
	}

	BootStatus CurrentBootStatus()
	{
		return {.applied = applied.load(), .failed = failed.load()};
	}

	void Boot(AddHostPatchesFn addHostPatches)
	{
		hostPatches = addHostPatches;

		auto logPath = platform::ThisModulePath().replace_filename("gmx.log");
		Log::AddSink(std::make_unique<FileLogSink>(logPath));
		Log::AddSink(std::make_unique<DebugOutputLogSink>());

		Log::Info("GMX {} loaded from {} into the {}", Version, platform::ThisModulePath().string(),
			ThisHost() == Host::Dedicated ? "dedicated server" : "client");

		if (platform::HasLaunchOption(platform::BackgroundOption))
		{
			if (auto background = platform::KeepWindowsInBackground(); background)
				Log::Info("{}: windows stay in the background", platform::BackgroundOption);
			else
				Log::Error("{}: {}", platform::BackgroundOption, background.error());
		}

		if (ThisHost() == Host::Dedicated)
		{
			bool on = platform::HasLaunchOption(GmxOption);
			StartSwitch(on);
			if (on)
				Log::Info("GMX is on ({})", GmxOption);
			else
				Log::Info("GMX is off until a GMX map loads (no {})", GmxOption);
		}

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
