#include "gmx/platform/module.h"

#include "gmx/platform/linux/elf_image.h"

#include <dlfcn.h>
#include <link.h>
#include <string>

namespace gmx::platform
{
	std::optional<ModuleImage> FindLoadedModule(std::string_view name)
	{
		return linux_elf::FindByName(name);
	}

	std::optional<ModuleImage> ModuleContaining(const void* address)
	{
		return linux_elf::FindContaining(address);
	}

	void* FindExport(const ModuleImage& image, std::string_view name)
	{
		// the handle of the object at this base, without loading anything
		Dl_info info{};
		if (!dladdr(image.image.data(), &info) || !info.dli_fname)
			return nullptr;
		auto* handle = dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD);
		if (!handle)
			return nullptr;
		auto* symbol = dlsym(handle, std::string(name).c_str());
		dlclose(handle);
		return symbol;
	}

	void ForEachLoadedModule(const std::function<void(const ModuleImage&)>& visit)
	{
		linux_elf::ForEach(visit);
	}
}
