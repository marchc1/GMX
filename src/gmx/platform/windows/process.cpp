#include "gmx/platform/process.h"

#include <array>
#include <string>
#include <windows.h>

namespace gmx::platform
{
	void WriteDebugOutput(std::string_view text)
	{
		OutputDebugStringA(std::string(text).c_str());
	}

	void TerminateCurrentProcess(int exitCode)
	{
		// ExitProcess can deadlock under the loader lock
		TerminateProcess(GetCurrentProcess(), static_cast<UINT>(exitCode));
		__assume(false);
	}

	std::filesystem::path ThisModulePath()
	{
		HMODULE module = nullptr;
		GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCWSTR>(&ThisModulePath), &module);

		std::array<wchar_t, MAX_PATH> path{};
		auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
		return std::wstring_view(path.data(), length);
	}
}
