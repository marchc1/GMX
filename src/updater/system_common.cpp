#include "updater/system.h"

#include <algorithm>
#include <system_error>

namespace gmx::updater
{
	namespace
	{
		/// Garry's Mod, and its dedicated server
		constexpr const char* AppIds[] = {"4000", "4020"};

		/// Every "key" "value" pair of a Valve KeyValues text with that key, in order
		std::vector<std::string> Values(std::string_view text, std::string_view key)
		{
			std::vector<std::string> values;
			std::string quoted = "\"" + std::string(key) + "\"";
			for (auto at = text.find(quoted); at != std::string_view::npos; at = text.find(quoted, at + 1))
			{
				auto open = text.find('"', at + quoted.size());
				auto end = text.find('\n', at);
				if (open == std::string_view::npos || (end != std::string_view::npos && open > end))
					continue;
				std::string value;
				for (auto i = open + 1; i < text.size() && text[i] != '"'; ++i)
				{
					// paths keep their backslashes doubled
					if (text[i] == '\\' && i + 1 < text.size() && text[i + 1] == '\\')
						++i;
					value += text[i];
				}
				values.push_back(value);
			}
			return values;
		}

		bool Exists(const std::filesystem::path& path)
		{
			std::error_code error;
			return std::filesystem::exists(path, error);
		}
	}

	std::filesystem::path PathFromText(std::string_view text)
	{
		return std::filesystem::path(std::u8string(text.begin(), text.end()));
	}

	std::string TextFromPath(const std::filesystem::path& path)
	{
		auto text = path.u8string();
		return std::string(text.begin(), text.end());
	}

	std::vector<std::filesystem::path> SteamGameFolders()
	{
		std::vector<std::filesystem::path> libraries;
		for (const auto& root : SteamRoots())
		{
			libraries.push_back(root);
			auto text = update::ReadText(root / "steamapps" / "libraryfolders.vdf");
			if (!text)
				continue;
			for (const auto& path : Values(*text, "path"))
				libraries.push_back(PathFromText(path));
		}
		std::vector<std::filesystem::path> folders;
		for (const auto& library : libraries)
		{
			for (const auto* app : AppIds)
			{
				auto manifest = update::ReadText(library / "steamapps" / (std::string("appmanifest_") + app + ".acf"));
				if (!manifest)
					continue;
				auto names = Values(*manifest, "installdir");
				if (names.empty())
					continue;
				auto folder = library / "steamapps" / "common" / PathFromText(names.front());
				std::error_code error;
				auto canonical = std::filesystem::weakly_canonical(folder, error);
				if (error)
					canonical = folder;
				if (KindOf(canonical) && std::find(folders.begin(), folders.end(), canonical) == folders.end())
					folders.push_back(canonical);
			}
		}
		return folders;
	}

	std::optional<update::Kind> KindOf(const std::filesystem::path& root)
	{
		if (!Exists(root / "garrysmod"))
			return std::nullopt;
		if (Exists(root / "srcds_linux64") || Exists(root / "srcds_run_x64"))
			return update::Kind::Linux64Dedicated;
		if (Exists(root / "srcds_win64.exe") || Exists(root / "srcds.exe"))
			return update::Kind::Win64Dedicated;
		if (Exists(root / "bin" / "win64" / "launcher.dll") || Exists(root / "gmod.exe"))
			return update::Kind::Win64Client;
		return std::nullopt;
	}

	std::vector<update::Kind> LocalKinds()
	{
#if defined(_WIN32)
		return {update::Kind::Win64Client, update::Kind::Win64Dedicated};
#else
		return {update::Kind::Linux64Dedicated};
#endif
	}
}
