#include "gmx/platform/module_watcher.h"

#include "gmx/hooking/detour.h"
#include "gmx/platform/linux/elf_image.h"

#include <dlfcn.h>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <unordered_set>

// No loader notification runs before an object's initializers here: dlopen is detoured, and what it mapped is reported
// as it returns, before its caller gets the handle. srcds only uses a module (CreateInterface) after that

namespace gmx::platform
{
	namespace
	{
		using DlopenFn = void* (*)(const char* file, int mode);

		struct Watch
		{
			std::recursive_mutex mutex;
			std::unordered_set<std::uintptr_t> seen;
			ModuleWatcher::Callback callback;
			std::optional<Detour> detour;
			DlopenFn original = nullptr;
		};

		Watch& Current()
		{
			static Watch watch;
			return watch;
		}

		/// Set while this thread reports: a dlopen inside a report (FindExport takes a handle with one) only returns
		thread_local bool reporting = false;

		/// Reports what's loaded now and wasn't before, again until nothing new turns up: a report may load more
		void ReportNew(Watch& watch)
		{
			std::scoped_lock lock(watch.mutex);
			reporting = true;
			bool found = true;
			while (found)
			{
				found = false;
				linux_elf::ForEach([&](const ModuleImage& image) {
					if (!watch.seen.insert(image.base).second || !watch.callback)
						return;
					found = true;
					watch.callback(image);
				});
			}
			reporting = false;
		}

		void* DlopenHook(const char* file, int mode)
		{
			auto& watch = Current();
			auto* handle = watch.original(file, mode);
			if (handle && !reporting)
				ReportNew(watch);
			return handle;
		}
	}

	struct ModuleWatcher::Impl
	{
	};

	ModuleWatcher::ModuleWatcher(Callback callback)
		: impl_(std::make_unique<Impl>())
	{
		auto& watch = Current();
		std::scoped_lock lock(watch.mutex);
		// what's loaded already was reported by ForEachLoadedModule
		linux_elf::ForEach([&](const ModuleImage& image) { watch.seen.insert(image.base); });
		watch.callback = std::move(callback);

		auto* target = dlsym(RTLD_DEFAULT, "dlopen");
		if (!target)
			throw std::runtime_error("no dlopen");
		auto detour = Detour::Create(target, reinterpret_cast<void*>(&DlopenHook));
		if (!detour)
			throw std::runtime_error("detouring dlopen: " + detour.error());
		watch.original = detour->Original<DlopenFn>();
		if (auto enabled = detour->EnableAlways(); !enabled)
			throw std::runtime_error("detouring dlopen: " + enabled.error());
		watch.detour = std::move(*detour);
	}

	ModuleWatcher::~ModuleWatcher()
	{
		auto& watch = Current();
		std::scoped_lock lock(watch.mutex);
		watch.detour.reset();
		watch.callback = nullptr;
	}
}
