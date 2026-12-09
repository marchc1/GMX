#include "gmx/platform/process.h"

#include <array>
#include <cstring>
#include <cwctype>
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

	bool IsDedicatedServer()
	{
		std::array<wchar_t, MAX_PATH> path{};
		auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
		auto name = std::filesystem::path(std::wstring_view(path.data(), length)).filename().wstring();
		for (auto& c : name)
			c = static_cast<wchar_t>(std::towlower(c));
		return name.starts_with(L"srcds");
	}

	bool WriteCode(void* address, std::span<const std::byte> bytes)
	{
		DWORD protection = 0;
		if (!VirtualProtect(address, bytes.size(), PAGE_EXECUTE_READWRITE, &protection))
			return false;
		std::memcpy(address, bytes.data(), bytes.size());
		VirtualProtect(address, bytes.size(), protection, &protection);
		FlushInstructionCache(GetCurrentProcess(), address, bytes.size());
		return true;
	}

	bool HasLaunchOption(std::string_view option)
	{
		std::wstring_view line(GetCommandLineW());
		std::wstring wide(option.begin(), option.end());

		// a whole token: options never need quoting
		for (auto at = line.find(wide); at != std::wstring_view::npos; at = line.find(wide, at + 1))
		{
			auto end = at + wide.size();
			bool startsToken = at == 0 || std::iswspace(line[at - 1]);
			bool endsToken = end == line.size() || std::iswspace(line[end]);
			if (startsToken && endsToken)
				return true;
		}
		return false;
	}

	std::optional<std::string> LaunchOptionValue(std::string_view option)
	{
		std::wstring_view line(GetCommandLineW());
		std::wstring wide(option.begin(), option.end());
		auto token = [&](std::size_t& at) {
			while (at < line.size() && std::iswspace(line[at]))
				++at;
			auto begin = at;
			while (at < line.size() && !std::iswspace(line[at]))
				++at;
			return line.substr(begin, at - begin);
		};
		for (std::size_t at = 0; at < line.size();)
		{
			if (token(at) != wide)
				continue;
			auto value = token(at);
			if (value.empty())
				return std::nullopt;
			// options are ASCII
			std::string narrow;
			for (auto c : value)
				narrow.push_back(static_cast<char>(c));
			return narrow;
		}
		return std::nullopt;
	}
}
