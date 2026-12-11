#include "gmx/platform/process.h"

#include <charconv>
#include <fcntl.h>
#include <spawn.h>
#include <system_error>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <unistd.h>
#include <utility>
#include <vector>
#include <dlfcn.h>
#include <sys/mman.h>

namespace gmx::platform
{
	void WriteDebugOutput(std::string_view text)
	{
		std::fwrite(text.data(), 1, text.size(), stderr);
	}

	void TerminateCurrentProcess(int exitCode)
	{
		_exit(exitCode);
	}

	std::filesystem::path ThisModulePath()
	{
		Dl_info info{};
		if (!dladdr(reinterpret_cast<void*>(&ThisModulePath), &info) || !info.dli_fname)
			return {};
		return std::filesystem::absolute(info.dli_fname);
	}

	bool IsDedicatedServer()
	{
		std::error_code error;
		auto name = std::filesystem::read_symlink("/proc/self/exe", error).filename().string();
		return name.starts_with("srcds");
	}

	bool WriteCode(void* address, std::span<const std::byte> bytes)
	{
		auto page = static_cast<std::uintptr_t>(sysconf(_SC_PAGESIZE));
		auto start = reinterpret_cast<std::uintptr_t>(address) & ~(page - 1);
		auto end = reinterpret_cast<std::uintptr_t>(address) + bytes.size();
		// code pages are read and execute: written with write added, then put back
		if (mprotect(reinterpret_cast<void*>(start), end - start, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
			return false;
		std::memcpy(address, bytes.data(), bytes.size());
		mprotect(reinterpret_cast<void*>(start), end - start, PROT_READ | PROT_EXEC);
		__builtin___clear_cache(static_cast<char*>(address), static_cast<char*>(address) + bytes.size());
		return true;
	}

	namespace
	{
		/// The process's arguments, as the kernel keeps them: NUL separated
		std::vector<std::string> LaunchArguments()
		{
			std::ifstream file("/proc/self/cmdline", std::ios::binary);
			std::string all{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
			std::vector<std::string> arguments;
			std::string current;
			for (auto c : all)
			{
				if (c == '\0')
					arguments.push_back(std::exchange(current, {}));
				else
					current.push_back(c);
			}
			if (!current.empty())
				arguments.push_back(std::move(current));
			return arguments;
		}
	}

	bool HasLaunchOption(std::string_view option)
	{
		return std::ranges::contains(LaunchArguments(), option);
	}

	std::optional<std::string> LaunchOptionValue(std::string_view option)
	{
		auto arguments = LaunchArguments();
		auto found = std::ranges::find(arguments, option);
		if (found == arguments.end() || std::next(found) == arguments.end() || std::next(found)->empty())
			return std::nullopt;
		return *std::next(found);
	}
	std::uint64_t CurrentProcessId()
	{
		return static_cast<std::uint64_t>(getpid());
	}

	std::filesystem::path CurrentExe()
	{
		std::error_code error;
		auto path = std::filesystem::read_symlink("/proc/self/exe", error);
		return error ? std::filesystem::path() : path;
	}

	std::string CurrentCommandLine()
	{
		std::ifstream file("/proc/self/cmdline", std::ios::binary);
		std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		std::replace(text.begin(), text.end(), '\0', ' ');
		while (!text.empty() && text.back() == ' ')
			text.pop_back();
		return text;
	}

	std::expected<void, std::string> StartDetached(const std::filesystem::path& program, std::string_view argument,
		const std::filesystem::path& directory)
	{
		// nothing of this process's goes with it, like the server's sockets
		std::error_code error;
		for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd", error))
		{
			int fd = -1;
			auto name = entry.path().filename().string();
			std::from_chars(name.data(), name.data() + name.size(), fd);
			if (fd > 2)
				fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | FD_CLOEXEC);
		}
		auto programText = program.string();
		std::string argumentText(argument);
		auto directoryText = directory.string();
		char* argv[] = {programText.data(), argumentText.data(), nullptr};
		posix_spawnattr_t attributes;
		posix_spawnattr_init(&attributes);
#if defined(POSIX_SPAWN_SETSID)
		posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSID);
#endif
		posix_spawn_file_actions_t actions;
		posix_spawn_file_actions_init(&actions);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 29))
		posix_spawn_file_actions_addchdir_np(&actions, directoryText.c_str());
#endif
		pid_t child = 0;
		int failed = posix_spawn(&child, programText.c_str(), &actions, &attributes, argv, environ);
		posix_spawn_file_actions_destroy(&actions);
		posix_spawnattr_destroy(&attributes);
		if (failed != 0)
			return std::unexpected(std::strerror(failed));
		return {};
	}
}
