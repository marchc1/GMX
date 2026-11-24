#pragma once

#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <string_view>

namespace gmx
{
	enum class LogLevel
	{
		Info,
		Warning,
		Error,
	};

	class LogSink
	{
	public:
		virtual ~LogSink() = default;
		virtual void Write(LogLevel level, std::string_view line) = 0;
	};

	class FileLogSink final : public LogSink
	{
	public:
		explicit FileLogSink(const std::filesystem::path& path);
		void Write(LogLevel level, std::string_view line) override;

	private:
		std::ofstream file_;
	};

	class DebugOutputLogSink final : public LogSink
	{
	public:
		void Write(LogLevel level, std::string_view line) override;
	};

	class Log
	{
	public:
		static void AddSink(std::unique_ptr<LogSink> sink);
		static void Write(LogLevel level, std::string_view message);

		template <class... Args>
		static void Info(std::format_string<Args...> format, Args&&... args)
		{
			Write(LogLevel::Info, std::format(format, std::forward<Args>(args)...));
		}

		template <class... Args>
		static void Warning(std::format_string<Args...> format, Args&&... args)
		{
			Write(LogLevel::Warning, std::format(format, std::forward<Args>(args)...));
		}

		template <class... Args>
		static void Error(std::format_string<Args...> format, Args&&... args)
		{
			Write(LogLevel::Error, std::format(format, std::forward<Args>(args)...));
		}
	};
}
