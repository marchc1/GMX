#include "updater/system.h"

#include <dlfcn.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <format>
#include <system_error>
#include <thread>

extern char** environ;

namespace gmx::updater
{
	namespace
	{
		std::vector<std::string> arguments;

		template <class Fn>
		Fn Symbol(void* library, const char* name)
		{
			auto* symbol = dlsym(library, name);
			Fn function = nullptr;
			static_assert(sizeof(function) == sizeof(symbol));
			std::memcpy(&function, &symbol, sizeof(function));
			return function;
		}

		/// Runs a program found on PATH and waits for it, telling progress while it runs. Its exit code, or nullopt
		/// when it isn't there
		std::optional<int> Run(const std::vector<std::string>& command, const std::function<void()>& waiting)
		{
			std::vector<char*> argv;
			for (const auto& part : command)
				argv.push_back(const_cast<char*>(part.c_str()));
			argv.push_back(nullptr);
			pid_t child = 0;
			if (posix_spawnp(&child, argv[0], nullptr, nullptr, argv.data(), environ) != 0)
				return std::nullopt;
			for (;;)
			{
				int status = 0;
				auto done = waitpid(child, &status, WNOHANG);
				if (done == child)
				{
					if (WIFEXITED(status))
					{
						// the shell's code for a program it couldn't find
						if (WEXITSTATUS(status) == 127)
							return std::nullopt;
						return WEXITSTATUS(status);
					}
					return -1;
				}
				if (done < 0 && errno != EINTR)
					return -1;
				if (waiting)
					waiting();
				std::this_thread::sleep_for(std::chrono::milliseconds(200));
			}
		}
	}

	void Initialize(int argc, char** argv)
	{
		for (int i = 1; i < argc; ++i)
			arguments.emplace_back(argv[i]);
	}

	std::vector<std::string> Arguments()
	{
		return arguments;
	}

	std::filesystem::path RunningExe()
	{
		std::error_code error;
		auto path = std::filesystem::read_symlink("/proc/self/exe", error);
		return error ? std::filesystem::path() : path;
	}

	std::optional<std::string> Environment(const char* name)
	{
		const char* value = std::getenv(name);
		if (!value)
			return std::nullopt;
		return std::string(value);
	}

	bool CanShowWindow()
	{
		auto display = Environment("DISPLAY");
		if (!display || display->empty())
			return false;
		auto* x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
		if (!x11)
			return false;
		using OpenDisplayFn = void* (*)(const char*);
		using CloseDisplayFn = int (*)(void*);
		auto open = Symbol<OpenDisplayFn>(x11, "XOpenDisplay");
		auto close = Symbol<CloseDisplayFn>(x11, "XCloseDisplay");
		bool opened = false;
		if (open && close)
		{
			if (auto* connection = open(nullptr))
			{
				close(connection);
				opened = true;
			}
		}
		dlclose(x11);
		return opened;
	}

	void UseConsole()
	{
	}

	bool WaitForExit(std::uint64_t pid, std::chrono::seconds timeout)
	{
		auto until = std::chrono::steady_clock::now() + timeout;
		while (kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM)
		{
			if (std::chrono::steady_clock::now() >= until)
				return false;
			std::this_thread::sleep_for(std::chrono::milliseconds(200));
		}
		return true;
	}

	std::expected<void, std::string> StartAgain(const update::Request&)
	{
		return std::unexpected("a dedicated server isn't started again: its own launcher does that");
	}

	std::expected<void, std::string> Download(const std::string& url, const std::filesystem::path& to,
		const std::function<void(std::uint64_t got, std::uint64_t total)>& progress)
	{
		auto part = to;
		part += ".part";
		auto partText = TextFromPath(part);
		auto waiting = [&] {
			std::error_code error;
			auto size = std::filesystem::file_size(part, error);
			if (!error && progress)
				progress(size, 0);
		};
		auto code = Run({"curl", "-fsSL", "--retry", "3", "-o", partText, url}, waiting);
		if (!code)
			code = Run({"wget", "-q", "-O", partText, url}, waiting);
		if (!code)
			return std::unexpected("downloading needs curl or wget, and neither is installed");
		if (*code != 0)
		{
			std::error_code error;
			std::filesystem::remove(part, error);
			return std::unexpected(std::format("can't download {}", url));
		}
		std::error_code error;
		std::filesystem::rename(part, to, error);
		if (error)
			return std::unexpected(std::format("can't write {}: {}", TextFromPath(to), error.message()));
		return {};
	}

	std::vector<std::filesystem::path> SteamRoots()
	{
		std::vector<std::filesystem::path> roots;
		auto home = Environment("HOME");
		if (!home)
			return roots;
		for (const char* relative : {".steam/steam", ".local/share/Steam", ".steam/root"})
		{
			std::error_code error;
			auto root = std::filesystem::canonical(std::filesystem::path(*home) / relative, error);
			if (!error && std::find(roots.begin(), roots.end(), root) == roots.end())
				roots.push_back(root);
		}
		return roots;
	}
}
