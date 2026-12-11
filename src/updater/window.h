#pragma once

#include "updater/job.h"

#include <filesystem>
#include <optional>

// The updater's window (Milsko). Given a job it shows its progress; without one it's the installer, asking where

namespace gmx::updater
{
	/// Whether the job ran and succeeded. closeWhenDone: the window goes by itself once the job succeeded. zip: what the
	/// installer puts in, instead of the latest release
	bool RunWindow(std::optional<Job> job, bool closeWhenDone, std::optional<std::filesystem::path> zip);
}
