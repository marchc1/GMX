#include "gmx/log.h"

#include "gmx/platform/process.h"

#include <mutex>
#include <vector>

namespace gmx
{
	namespace
	{
		struct LogState
		{
			std::mutex mutex;
			std::vector<std::unique_ptr<LogSink>> sinks;
		};

		LogState& State()
		{
			static LogState state;
			return state;
		}

		std::string_view Prefix(LogLevel level)
		{
			switch (level)
			{
			case LogLevel::Info:
				return "[GMX] ";
			case LogLevel::Warning:
				return "[GMX] WARNING: ";
			case LogLevel::Error:
				return "[GMX] ERROR: ";
			}
			return "[GMX] ";
		}
	}

	FileLogSink::FileLogSink(const std::filesystem::path& path)
		: file_(path, std::ios::out | std::ios::trunc)
	{
	}

	void FileLogSink::Write(LogLevel, std::string_view line)
	{
		file_ << line << '\n';
		file_.flush();
	}

	void DebugOutputLogSink::Write(LogLevel, std::string_view line)
	{
		platform::WriteDebugOutput(std::format("{}\n", line));
	}

	void Log::AddSink(std::unique_ptr<LogSink> sink)
	{
		auto& state = State();
		std::scoped_lock lock(state.mutex);
		state.sinks.push_back(std::move(sink));
	}

	void Log::Write(LogLevel level, std::string_view message)
	{
		auto line = std::format("{}{}", Prefix(level), message);

		auto& state = State();
		std::scoped_lock lock(state.mutex);
		for (auto& sink : state.sinks)
			sink->Write(level, line);
	}
}
