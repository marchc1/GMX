#include "gmx/platform/module.h"

#include "gmx/platform/windows/pe_image.h"

#include <array>
#include <filesystem>
#include <vector>
#include <windows.h>
#include <psapi.h>

namespace gmx::platform
{
	namespace
	{
		std::string NameOf(HMODULE module)
		{
			std::array<wchar_t, MAX_PATH> path{};
			auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
			auto fileName = std::filesystem::path(std::wstring_view(path.data(), length)).filename();
			return windows::LowercaseName(fileName.native());
		}
	}

	std::optional<ModuleImage> FindLoadedModule(std::string_view name)
	{
		auto module = GetModuleHandleA(std::string(name).c_str());
		if (!module)
			return std::nullopt;

		return windows::ImageFromBase(module, NameOf(module));
	}

	std::optional<ModuleImage> ModuleContaining(const void* address)
	{
		HMODULE module = nullptr;
		if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				static_cast<LPCWSTR>(address), &module))
			return std::nullopt;

		return windows::ImageFromBase(module, NameOf(module));
	}

	void* FindExport(const ModuleImage& image, std::string_view name)
	{
		auto module = reinterpret_cast<HMODULE>(image.base);
		return reinterpret_cast<void*>(GetProcAddress(module, std::string(name).c_str()));
	}

	void ForEachLoadedModule(const std::function<void(const ModuleImage&)>& visit)
	{
		auto process = GetCurrentProcess();
		std::vector<HMODULE> modules(256);

		DWORD needed = 0;
		while (true)
		{
			auto bytes = static_cast<DWORD>(modules.size() * sizeof(HMODULE));
			if (!EnumProcessModules(process, modules.data(), bytes, &needed))
				return;
			if (needed <= bytes)
				break;
			modules.resize(needed / sizeof(HMODULE));
		}

		modules.resize(needed / sizeof(HMODULE));
		for (auto module : modules)
			visit(windows::ImageFromBase(module, NameOf(module)));
	}
}
