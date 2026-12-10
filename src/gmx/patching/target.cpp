#include "gmx/patching/target.h"

#include "gmx/log.h"
#include "gmx/platform/process.h"

#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>

namespace gmx
{
	std::string_view NameOf(Os os)
	{
		switch (os)
		{
		case Os::Windows:
			return "windows";
		case Os::Linux:
			return "linux";
		default:
			return "any";
		}
	}

	std::string_view NameOf(Branch branch)
	{
		switch (branch)
		{
		case Branch::Public:
			return "public";
		case Branch::Dev:
			return "dev";
		case Branch::Prerelease:
			return "prerelease";
		case Branch::X86_64:
			return "x86-64";
		default:
			return "any";
		}
	}

	std::string_view NameOf(Arch arch)
	{
		switch (arch)
		{
		case Arch::X64:
			return "x64";
		case Arch::X86:
			return "x86";
		default:
			return "any";
		}
	}

	std::string_view NameOf(Side side)
	{
		switch (side)
		{
		case Side::Client:
			return "client";
		case Side::Dedicated:
			return "dedicated";
		default:
			return "any";
		}
	}

	std::string Describe(const Target& target)
	{
		return std::format("{} {} {} {}", NameOf(target.os), NameOf(target.branch), NameOf(target.arch), NameOf(target.side));
	}

	Branch BranchNamed(std::string_view name)
	{
		if (name == "dev")
			return Branch::Dev;
		if (name == "prerelease")
			return Branch::Prerelease;
		if (name == "x86-64")
			return Branch::X86_64;
		return Branch::Public;
	}

	namespace
	{
		/// garrysmod/garrysmod.ver's third line: "261209\n2152\ndev". The game runs from its root; GMX's own binary
		/// sits in it (srcds) or two below it (bin/win64)
		std::optional<std::string> BranchLine()
		{
			std::error_code error;
			std::filesystem::path roots[] = {
				std::filesystem::current_path(error),
				platform::ThisModulePath().parent_path(),
				platform::ThisModulePath().parent_path().parent_path().parent_path(),
			};
			for (const auto& root : roots)
			{
				std::ifstream file(root / "garrysmod" / "garrysmod.ver");
				if (!file)
					continue;
				std::string line;
				for (int i = 0; i < 3 && std::getline(file, line); ++i)
				{
				}
				while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
					line.pop_back();
				return line;
			}
			return std::nullopt;
		}

		Target Detect()
		{
			Target target;
#if defined(_WIN32)
			target.os = Os::Windows;
#else
			target.os = Os::Linux;
#endif
			target.arch = sizeof(void*) == 8 ? Arch::X64 : Arch::X86;
			target.side = platform::IsDedicatedServer() ? Side::Dedicated : Side::Client;

			auto line = BranchLine();
			target.branch = BranchNamed(line.value_or(""));
			if (!line)
				Log::Warning("garrysmod/garrysmod.ver not found: taking the public branch");
			else if (NameOf(target.branch) != *line && !(line->empty() || *line == "public"))
				Log::Warning("branch '{}' isn't one GMX knows: taking the public branch", *line);
			Log::Info("build: {}", Describe(target));
			return target;
		}
	}

	const Target& CurrentTarget()
	{
		static const Target target = Detect();
		return target;
	}
}
