#include "gmx/platform/watchpoints.h"

// Not on Linux yet: a thread's own debug registers take perf_event_open breakpoints there

namespace gmx::platform
{
	std::expected<WriteWatchpoints, std::string> WriteWatchpoints::Install()
	{
		return std::unexpected("write watchpoints aren't on Linux yet");
	}

	WriteWatchpoints::~WriteWatchpoints() = default;

	WriteWatchpoints::WriteWatchpoints(WriteWatchpoints&& other) noexcept : owner_(other.owner_)
	{
		other.owner_ = false;
	}

	std::expected<void, std::string> WriteWatchpoints::Watch(int, const void*, std::size_t)
	{
		return std::unexpected("write watchpoints aren't on Linux yet");
	}

	std::expected<void, std::string> WriteWatchpoints::Clear(int)
	{
		return {};
	}

	std::vector<WatchHit> WriteWatchpoints::TakeHits()
	{
		return {};
	}

	std::size_t WriteWatchpoints::Dropped() const
	{
		return 0;
	}
}
