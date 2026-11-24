#pragma once

#include "gmx/platform/module.h"

#include <functional>
#include <memory>

namespace gmx::platform
{
	/// Calls back whenever a module gets mapped into the process.
	/// NOTE: Runs before the module's own initializers, with the loader lock held.
	class ModuleWatcher
	{
	public:
		using Callback = std::function<void(const ModuleImage&)>;

		explicit ModuleWatcher(Callback callback);
		~ModuleWatcher();

		ModuleWatcher(const ModuleWatcher&) = delete;
		ModuleWatcher& operator=(const ModuleWatcher&) = delete;

	private:
		struct Impl;
		std::unique_ptr<Impl> impl_;
	};
}
