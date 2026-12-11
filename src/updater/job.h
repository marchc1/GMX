#pragma once

#include "update/update_files.h"

#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

// What the updater does once it knows the install: waits for the game to close if it was asked to, downloads the
// latest release for the install's kind, and puts it in

namespace gmx::updater
{
	struct Job
	{
		std::filesystem::path root;
		update::Kind kind = update::Kind::Win64Client;
		/// From the game, when it closed for this
		std::optional<update::Request> request;
		/// A release zip to put in instead of the latest one from GitHub
		std::optional<std::filesystem::path> zip;
	};

	/// A job's progress, read by whatever shows it. Thread safe
	class Status
	{
	public:
		struct View
		{
			std::string text;
			/// 0 to 1, below 0 when unknown
			double progress = -1.0;
			bool finished = false;
			bool succeeded = false;
		};

		/// Called on each line as it's said, from the job's thread
		std::function<void(const std::string& line)> onLine;

		void Say(std::string text);
		void Progress(double progress);
		void Finish(bool succeeded, std::string text);
		View Read() const;

	private:
		mutable std::mutex mutex_;
		View view_;
	};

	/// Where the latest release's zip for a kind is
	std::string ReleaseUrl(update::Kind kind);
	/// The environment variable naming a release zip to install, as --zip does
	inline constexpr const char* ZipVariable = "GMX_UPDATE_ZIP";

	/// The install's root from where its updater is
	std::filesystem::path RootFromUpdater(const std::filesystem::path& updaterDirectory, update::Kind kind);

	void Run(const Job& job, Status& status);
}
