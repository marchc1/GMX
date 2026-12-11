// GMX's installer and updater, one program. Beside an install's manifest it updates that install; anywhere else it
// installs GMX into the Garry's Mod or dedicated server folder it's given. gmx_update in the game starts it with
// --update, after writing what to start again once it's done (update_files.h)

#include "gmx/version.h"
#include "update/apply.h"
#include "update/update_files.h"
#include "updater/job.h"
#include "updater/system.h"
#include "updater/window.h"

#include <algorithm>
#include <cstdio>
#include <format>
#include <optional>
#include <string>
#include <system_error>

namespace
{
	using namespace gmx;
	using namespace gmx::updater;

	constexpr const char* Usage = "GMX installer and updater\n"
								  "\n"
								  "  gmx_updater                  update the install it's in, or install GMX (with a window)\n"
								  "  gmx_updater --dir <folder>   install or update GMX in that Garry's Mod or dedicated server folder\n"
								  "  gmx_updater --update         update the install it's in, as gmx_update in the game does\n"
								  "  --zip <file>                 put in that release zip instead of the latest from GitHub (or GMX_UPDATE_ZIP)\n"
								  "  --console                    no window, only text\n";

	struct Options
	{
		bool update = false;
		bool console = false;
		bool help = false;
		std::optional<std::filesystem::path> directory;
		std::optional<std::filesystem::path> zip;
		std::optional<std::string> error;
	};

	Options Parse(const std::vector<std::string>& arguments)
	{
		Options options;
		for (std::size_t i = 0; i < arguments.size(); ++i)
		{
			const auto& argument = arguments[i];
			if (argument == "--update")
				options.update = true;
			else if (argument == "--console")
				options.console = true;
			else if (argument == "--help" || argument == "-h")
				options.help = true;
			else if (argument == "--dir" && i + 1 < arguments.size())
				options.directory = PathFromText(arguments[++i]);
			else if (argument == "--zip" && i + 1 < arguments.size())
				options.zip = PathFromText(arguments[++i]);
			else
				options.error = std::format("unknown option {}", argument);
		}
		return options;
	}

	void Print(const std::string& line)
	{
		std::printf("GMX: %s\n", line.c_str());
		std::fflush(stdout);
	}

	/// The install this updater is in
	std::optional<Job> ThisInstall()
	{
		auto directory = RunningExe().parent_path();
		for (auto kind : LocalKinds())
		{
			auto root = RootFromUpdater(directory, kind);
			if (update::InstalledManifest(root, kind))
				return Job{.root = root, .kind = kind};
		}
		return std::nullopt;
	}

	bool RunConsole(const Job& job)
	{
		Status status;
		status.onLine = &Print;
		Run(job, status);
		return status.Read().succeeded;
	}
}

int Main(int argc, char** argv)
{
	Initialize(argc, argv);
	auto options = Parse(Arguments());
	bool window = !options.console && !options.help && !options.error && CanShowWindow();
	if (!window)
		UseConsole();
	if (options.help || options.error)
	{
		if (options.error)
			Print(*options.error);
		std::fputs(Usage, stdout);
		return options.error ? 1 : 0;
	}

	std::optional<Job> job;
	if (options.directory)
	{
		std::error_code error;
		auto root = std::filesystem::weakly_canonical(*options.directory, error);
		if (error)
			root = *options.directory;
		auto kind = KindOf(root);
		auto kinds = LocalKinds();
		if (!kind || std::find(kinds.begin(), kinds.end(), *kind) == kinds.end())
		{
			Print(std::format("{} isn't a Garry's Mod install GMX can go in", TextFromPath(root)));
			return 1;
		}
		job = Job{.root = root, .kind = *kind};
	}
	else if (auto here = ThisInstall())
	{
		job = here;
		auto requestPath = RunningExe().parent_path() / std::string(update::RequestName);
		if (options.update)
		{
			if (auto text = update::ReadText(requestPath))
			{
				std::error_code error;
				std::filesystem::remove(requestPath, error);
				if (auto request = update::ParseRequest(*text))
					job->request = *request;
				else
					Print(std::format("the game's request: {}", request.error()));
			}
		}
	}
	else if (options.update)
	{
		Print("this updater isn't in a GMX install");
		return 1;
	}

	if (!job && !window)
	{
		Print("give the Garry's Mod or dedicated server folder with --dir");
		for (const auto& found : SteamGameFolders())
			Print(std::format("Steam has one at {}", TextFromPath(found)));
		std::fputs(Usage, stdout);
		return 1;
	}

	if (!options.zip)
	{
		if (auto zip = Environment(ZipVariable); zip && !zip->empty())
			options.zip = PathFromText(*zip);
	}
	if (job)
		job->zip = options.zip;

	bool relaunch = job && job->request && job->request->relaunch;
	// started by the game or a server, it goes by itself once it worked
	bool succeeded = window ? RunWindow(job, job && job->request, options.zip) : RunConsole(*job);
	// the game comes back either way: when the update failed, as it was
	if (relaunch)
	{
		if (auto started = StartAgain(*job->request); !started)
			Print(started.error());
	}
	return succeeded ? 0 : 1;
}

int main(int argc, char** argv)
{
	try
	{
		return Main(argc, argv);
	}
	catch (const std::exception& exception)
	{
		Print(std::format("stopped: {}", exception.what()));
		return 1;
	}
}
