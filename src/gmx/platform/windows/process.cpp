#include "gmx/platform/process.h"

#include <system_error>
#include <algorithm>
#include <array>
#include <cstring>
#include <cwctype>
#include <string>
#include <utility>
#include <vector>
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

	namespace
	{
		/// The command line split into arguments, quotes removed: Proton quotes every one ("-gmx"), Steam on Windows none.
		/// Not CommandLineToArgvW, which would load shell32 under the loader lock
		std::vector<std::wstring> LaunchArguments()
		{
			std::wstring_view line(GetCommandLineW());
			std::vector<std::wstring> arguments;
			std::wstring current;
			bool inArgument = false;
			bool quoted = false;
			for (auto c : line)
			{
				if (c == L'"')
				{
					quoted = !quoted;
					inArgument = true;
				}
				else if (!quoted && std::iswspace(c))
				{
					if (inArgument)
						arguments.push_back(std::exchange(current, {}));
					inArgument = false;
				}
				else
				{
					current.push_back(c);
					inArgument = true;
				}
			}
			if (inArgument)
				arguments.push_back(std::move(current));
			return arguments;
		}
	}

	bool HasLaunchOption(std::string_view option)
	{
		std::wstring wide(option.begin(), option.end());
		return std::ranges::contains(LaunchArguments(), wide);
	}

	std::optional<std::string> LaunchOptionValue(std::string_view option)
	{
		std::wstring wide(option.begin(), option.end());
		auto arguments = LaunchArguments();
		auto found = std::ranges::find(arguments, wide);
		if (found == arguments.end() || std::next(found) == arguments.end() || std::next(found)->empty())
			return std::nullopt;
		// options are ASCII
		std::string narrow;
		for (auto c : *std::next(found))
			narrow.push_back(static_cast<char>(c));
		return narrow;
	}
	std::uint64_t CurrentProcessId()
	{
		return GetCurrentProcessId();
	}

	std::filesystem::path CurrentExe()
	{
		std::wstring path(MAX_PATH, L'\0');
		for (;;)
		{
			auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
			if (length < path.size())
			{
				path.resize(length);
				return path;
			}
			path.resize(path.size() * 2);
		}
	}

	std::string CurrentCommandLine()
	{
		std::wstring_view wide = GetCommandLineW();
		if (wide.empty())
			return {};
		int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
		std::string narrow(static_cast<std::size_t>(size), '\0');
		WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), narrow.data(), size, nullptr, nullptr);
		return narrow;
	}

	std::expected<void, std::string> StartDetached(const std::filesystem::path& program, std::string_view argument,
		const std::filesystem::path& directory)
	{
		auto commandLine = L"\"" + program.wstring() + L"\" " + std::wstring(argument.begin(), argument.end());
		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process{};
		if (!CreateProcessW(program.c_str(), commandLine.data(), nullptr, nullptr, FALSE, DETACHED_PROCESS, nullptr,
				directory.c_str(), &startup, &process))
			return std::unexpected(std::system_category().message(static_cast<int>(GetLastError())));
		CloseHandle(process.hThread);
		CloseHandle(process.hProcess);
		return {};
	}
}
