#include "update/update_files.h"

#include <charconv>
#include <format>
#include <fstream>
#include <sstream>
#include <system_error>

namespace gmx::update
{
	namespace
	{
		constexpr std::string_view ManifestHeader = "gmx-manifest 1";

		std::string PathText(const std::filesystem::path& path)
		{
			auto text = path.u8string();
			return std::string(text.begin(), text.end());
		}

		std::filesystem::path TextPath(std::string_view text)
		{
			return std::filesystem::path(std::u8string(text.begin(), text.end()));
		}

		/// Well-formed UTF-8, without control characters
		bool PlainText(std::string_view text)
		{
			for (std::size_t i = 0; i < text.size();)
			{
				auto c = static_cast<unsigned char>(text[i]);
				if (c < 0x20 || c == 0x7f)
					return false;
				int length = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xe ? 3 : (c >> 3) == 0x1e ? 4 : 0;
				if (!length || i + length > text.size())
					return false;
				std::uint32_t point = length == 1 ? c : c & (0x7f >> length);
				for (int k = 1; k < length; ++k)
				{
					auto next = static_cast<unsigned char>(text[i + k]);
					if ((next & 0xc0) != 0x80)
						return false;
					point = point << 6 | (next & 0x3f);
				}
				// overlong, surrogate or past Unicode
				static constexpr std::uint32_t least[] = {0, 0, 0x80, 0x800, 0x10000};
				if (point < least[length] || (point >= 0xd800 && point <= 0xdfff) || point > 0x10ffff)
					return false;
				i += length;
			}
			return true;
		}

		/// Each line's key and the rest after one space
		template <class Fn>
		void ForEachLine(std::string_view text, Fn&& fn)
		{
			while (!text.empty())
			{
				auto end = text.find('\n');
				auto line = text.substr(0, end);
				text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
				if (!line.empty() && line.back() == '\r')
					line.remove_suffix(1);
				if (line.empty())
					continue;
				auto space = line.find(' ');
				fn(line.substr(0, space), space == std::string_view::npos ? std::string_view{} : line.substr(space + 1));
			}
		}

		template <class T>
		std::optional<T> Number(std::string_view text)
		{
			T value{};
			auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
			if (error != std::errc{} || end != text.data() + text.size())
				return std::nullopt;
			return value;
		}
	}

	std::string_view KindName(Kind kind)
	{
		switch (kind)
		{
		case Kind::Win64Client:
			return "win64-client";
		case Kind::Win64Dedicated:
			return "win64-dedicated";
		case Kind::Linux64Dedicated:
			return "linux64-dedicated";
		}
		return "";
	}

	std::optional<Kind> KindNamed(std::string_view name)
	{
		for (auto kind : {Kind::Win64Client, Kind::Win64Dedicated, Kind::Linux64Dedicated})
		{
			if (KindName(kind) == name)
				return kind;
		}
		return std::nullopt;
	}

	std::filesystem::path UpdaterDirectory(Kind kind)
	{
		return kind == Kind::Win64Client ? std::filesystem::path("bin") / "win64" : std::filesystem::path();
	}

	std::string AssetName(Kind kind)
	{
		return std::format("gmx-{}.zip", KindName(kind));
	}

	std::string FormatManifest(const Manifest& manifest)
	{
		auto text = std::format("{}\nrelease {}\nkind {}\n", ManifestHeader, manifest.release, KindName(manifest.kind));
		for (const auto& file : manifest.files)
			text += std::format("file {}\n", file);
		return text;
	}

	bool SafePath(std::string_view path)
	{
		if (path.empty() || !PlainText(path) || path.front() == '/' || path.find('\\') != std::string_view::npos || path.find(':') != std::string_view::npos)
			return false;
		while (!path.empty())
		{
			auto end = path.find('/');
			auto part = path.substr(0, end);
			if (part.empty() || part == "." || part == "..")
				return false;
			path = end == std::string_view::npos ? std::string_view{} : path.substr(end + 1);
			if (end != std::string_view::npos && path.empty())
				return false;
		}
		return true;
	}

	std::expected<Manifest, std::string> ParseManifest(std::string_view text)
	{
		if (!text.starts_with(ManifestHeader))
			return std::unexpected("not a GMX manifest");
		Manifest manifest;
		bool kind = false;
		std::optional<std::string> error;
		ForEachLine(text.substr(ManifestHeader.size()), [&](std::string_view key, std::string_view value) {
			if (error)
				return;
			if (key == "release")
			{
				auto release = Number<std::uint32_t>(value);
				if (!release)
					error = std::format("bad release '{}'", value);
				else
					manifest.release = *release;
			}
			else if (key == "kind")
			{
				auto named = KindNamed(value);
				if (!named)
					error = std::format("unknown kind '{}'", value);
				else
				{
					manifest.kind = *named;
					kind = true;
				}
			}
			else if (key == "file")
			{
				if (!SafePath(value))
					error = std::format("bad file '{}'", value);
				else
					manifest.files.emplace_back(value);
			}
		});
		if (error)
			return std::unexpected(*error);
		if (!kind)
			return std::unexpected("the manifest has no kind");
		return manifest;
	}

	std::string FormatRequest(const Request& request)
	{
		return std::format("pid {}\nrelaunch {}\nexe {}\ndirectory {}\ncommand {}\n", request.pid, request.relaunch ? 1 : 0,
			PathText(request.exe), PathText(request.directory), request.commandLine);
	}

	std::expected<Request, std::string> ParseRequest(std::string_view text)
	{
		Request request;
		bool pid = false;
		bool bad = false;
		ForEachLine(text, [&](std::string_view key, std::string_view value) {
			if (key == "pid")
			{
				auto number = Number<std::uint64_t>(value);
				pid = number.has_value();
				request.pid = number.value_or(0);
			}
			else if (key == "relaunch")
				request.relaunch = value == "1";
			else if (key == "exe" || key == "directory")
			{
				if (!PlainText(value))
					bad = true;
				else
					(key == "exe" ? request.exe : request.directory) = TextPath(value);
			}
			else if (key == "command")
				request.commandLine = std::string(value);
		});
		if (!pid)
			return std::unexpected("the request has no process");
		if (bad)
			return std::unexpected("the request's paths aren't UTF-8");
		if (request.relaunch && request.exe.empty())
			return std::unexpected("the request has nothing to start again");
		return request;
	}

	std::expected<std::string, std::string> ReadText(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file)
			return std::unexpected(std::format("can't read {}", PathText(path)));
		std::ostringstream text;
		text << file.rdbuf();
		return text.str();
	}

	std::expected<void, std::string> WriteText(const std::filesystem::path& path, std::string_view text)
	{
		auto temporary = path;
		temporary += ".tmp";
		{
			std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
			if (!file)
				return std::unexpected(std::format("can't write {}", PathText(temporary)));
			file.write(text.data(), static_cast<std::streamsize>(text.size()));
			if (!file)
				return std::unexpected(std::format("can't write {}", PathText(temporary)));
		}
		std::error_code error;
		std::filesystem::rename(temporary, path, error);
		if (error)
			return std::unexpected(std::format("can't replace {}: {}", PathText(path), error.message()));
		return {};
	}
}
