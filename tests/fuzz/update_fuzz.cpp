#include "update/apply.h"
#include "update/update_files.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <string_view>

namespace update = gmx::update;

// What the updater reads: the manifest and request files, and a release zip it puts in an install. The first byte
// picks which. A zip goes into an install folder inside a sandbox folder, and nothing may land outside the install
namespace
{
	std::filesystem::path Sandbox()
	{
		static const std::filesystem::path path = [] {
			std::random_device random;
			auto made = std::filesystem::temp_directory_path() / ("gmx_update_fuzz_" + std::to_string(random()));
			std::filesystem::create_directories(made);
			return made;
		}();
		return path;
	}

	void CheckPaths(const update::Manifest& manifest)
	{
		for (const auto& file : manifest.files)
		{
			if (!update::SafePath(file))
				std::abort();
			std::filesystem::path asPath(std::u8string(file.begin(), file.end()));
			if (asPath.is_absolute() || asPath.has_root_name())
				std::abort();
			for (const auto& part : asPath)
			{
				if (part == ".." || part == ".")
					std::abort();
			}
		}
	}
}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size)
{
	if (size < 1)
		return 0;
	std::string_view text(reinterpret_cast<const char*>(data + 1), size - 1);
	switch (data[0] % 3)
	{
	case 0:
		if (auto manifest = update::ParseManifest(text))
			CheckPaths(*manifest);
		break;
	case 1:
		if (auto request = update::ParseRequest(text); request && request->relaunch && request->exe.empty())
			std::abort();
		break;
	default:
	{
		auto sandbox = Sandbox();
		std::error_code error;
		std::filesystem::remove_all(sandbox, error);
		// a few folders deep, so a path that climbs out lands in the sandbox
		auto root = sandbox / "a" / "b" / "install";
		std::filesystem::create_directories(root);
		auto zip = sandbox / "release.zip";
		std::ofstream(zip, std::ios::binary).write(text.data(), static_cast<std::streamsize>(text.size()));
		update::ApplyOptions options{.root = root, .zip = zip, .kind = static_cast<update::Kind>(data[0] / 3 % 3)};
		if (auto applied = update::ApplyRelease(options))
			CheckPaths(*applied);
		for (const auto& entry : std::filesystem::recursive_directory_iterator(sandbox))
		{
			const auto& path = entry.path();
			if (path == zip || path == sandbox / "a" || path == sandbox / "a" / "b" || path == root)
				continue;
			auto inside = std::filesystem::relative(path, root);
			if (inside.empty() || *inside.begin() == "..")
				std::abort();
		}
		break;
	}
	}
	return 0;
}
