#include "updater/job.h"

#include "gmx/version.h"
#include "update/apply.h"
#include "updater/system.h"

#include <format>
#include <system_error>

namespace gmx::updater
{
	namespace
	{
		/// How long the game gets to close before the update gives up
		constexpr auto CloseTimeout = std::chrono::seconds(120);
		constexpr std::string_view DownloadName = "gmx_download.zip";
	}

	void Status::Say(std::string text)
	{
		{
			std::scoped_lock lock(mutex_);
			view_.text = text;
			view_.progress = -1.0;
		}
		if (onLine)
			onLine(text);
	}

	void Status::Progress(double progress)
	{
		std::scoped_lock lock(mutex_);
		view_.progress = progress;
	}

	void Status::Finish(bool succeeded, std::string text)
	{
		{
			std::scoped_lock lock(mutex_);
			view_.text = text;
			view_.progress = succeeded ? 1.0 : -1.0;
			view_.finished = true;
			view_.succeeded = succeeded;
		}
		if (onLine)
			onLine(text);
	}

	Status::View Status::Read() const
	{
		std::scoped_lock lock(mutex_);
		return view_;
	}

	std::string ReleaseUrl(update::Kind kind)
	{
		return std::format("https://github.com/{}/releases/latest/download/{}", Repository, update::AssetName(kind));
	}

	std::filesystem::path RootFromUpdater(const std::filesystem::path& updaterDirectory, update::Kind kind)
	{
		auto root = updaterDirectory;
		auto relative = update::UpdaterDirectory(kind);
		for (auto part = relative.begin(); part != relative.end(); ++part)
			root = root.parent_path();
		return root;
	}

	namespace
	{
		void RunUnguarded(const Job& job, Status& status)
		{
			if (job.request && job.request->pid)
			{
				status.Say("Waiting for Garry's Mod to close");
				if (!WaitForExit(job.request->pid, CloseTimeout))
					return status.Finish(false, "Garry's Mod didn't close, so nothing was changed");
			}

			auto directory = job.root / update::UpdaterDirectory(job.kind);
			std::error_code error;
			std::filesystem::create_directories(directory, error);
			auto zip = job.zip.value_or(directory / std::string(DownloadName));
			if (!job.zip)
			{
				status.Say("Downloading GMX");
				auto downloaded = Download(ReleaseUrl(job.kind), zip, [&](std::uint64_t got, std::uint64_t total) {
					status.Progress(total ? static_cast<double>(got) / static_cast<double>(total) : -1.0);
				});
				if (!downloaded)
				{
					auto part = zip;
					part += ".part";
					std::filesystem::remove(part, error);
					return status.Finish(false, downloaded.error());
				}
			}

			update::ApplyOptions options;
			options.root = job.root;
			options.zip = zip;
			options.kind = job.kind;
			options.runningUpdater = RunningExe();
			options.say = [&](std::string_view text) { status.Say(std::string(text)); };
			auto applied = update::ApplyRelease(options);
			if (!job.zip)
				std::filesystem::remove(zip, error);
			if (!applied)
				return status.Finish(false, applied.error());
			status.Finish(true, applied->release ? std::format("GMX {} is installed", applied->release) : std::string("GMX (a dev build) is installed"));
		}
	}

	void Run(const Job& job, Status& status)
	{
		try
		{
			RunUnguarded(job, status);
		}
		catch (const std::exception& exception)
		{
			status.Finish(false, std::format("the update stopped: {}", exception.what()));
		}
	}
}
