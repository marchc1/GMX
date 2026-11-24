#include "gmx/boot.h"

#include "gmx/fatal.h"
#include "gmx/log.h"
#include "gmx/patching/patch_registry.h"
#include "gmx/platform/module_watcher.h"
#include "gmx/platform/process.h"
#include "gmx/version.h"

#include <exception>
#include <format>
#include <mutex>

namespace gmx
{
	namespace
	{
		std::mutex patchMutex;

		PatchRegistry& Patches()
		{
			static PatchRegistry registry;
			return registry;
		}

		void OnModuleLoaded(const ModuleImage& image)
		{
			std::scoped_lock lock(patchMutex);

			Log::Info("module {} at {:#x}", image.name, image.base);

			auto failures = Patches().ApplyFor(image);
			if (failures.empty())
				return;

			for (const auto& failure : failures)
				Log::Error("patch {} failed on {}: {}", failure.patch, image.name, failure.reason);

			Fatal(std::format("{} patch(es) failed on {}", failures.size(), image.name));
		}
	}

	void Boot()
	{
		auto logPath = platform::ThisModulePath().replace_filename("gmx.log");
		Log::AddSink(std::make_unique<FileLogSink>(logPath));
		Log::AddSink(std::make_unique<DebugOutputLogSink>());

		Log::Info("GMX {} loaded from {}", Version, platform::ThisModulePath().string());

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
