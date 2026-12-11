#include "update/apply.h"
#include "update/update_files.h"

#include "miniz.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>

namespace update = gmx::update;

namespace
{
	/// Fixed seeds: a failure comes back the same way
	std::mt19937 Random(unsigned seed)
	{
		return std::mt19937(seed);
	}

	/// The text with a few bytes flipped, cut, put in or doubled
	std::string Mutate(std::string text, std::mt19937& random)
	{
		std::uniform_int_distribution<int> what(0, 4);
		int edits = 1 + static_cast<int>(random() % 4);
		for (int e = 0; e < edits; ++e)
		{
			auto at = text.empty() ? 0 : random() % text.size();
			switch (what(random))
			{
			case 0:
				if (!text.empty())
					text[at] = static_cast<char>(random());
				break;
			case 1:
				text.resize(at);
				break;
			case 2:
				text.insert(text.begin() + static_cast<std::ptrdiff_t>(at), static_cast<char>(random()));
				break;
			case 3:
				if (!text.empty())
					text.insert(at, text.substr(at, random() % 16));
				break;
			default:
			{
				static const char* pieces[] = {"../", "/", "\\", ":", "\n", "\r\n", "file ", "kind ", "release ", " ", "\0", ".."};
				text.insert(at, pieces[random() % std::size(pieces)]);
				break;
			}
			}
		}
		return text;
	}

	class TempFolder
	{
	public:
		TempFolder()
		{
			std::random_device random;
			path_ = std::filesystem::temp_directory_path() / ("gmx_update_fuzz_" + std::to_string(random()) + std::to_string(random()));
			std::filesystem::create_directories(path_);
		}
		~TempFolder()
		{
			std::error_code error;
			std::filesystem::remove_all(path_, error);
		}
		const std::filesystem::path& Path() const { return path_; }

	private:
		std::filesystem::path path_;
	};

	std::string ReadAll(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	}

	/// Every file under root and its bytes
	std::map<std::string, std::string> Snapshot(const std::filesystem::path& root)
	{
		std::map<std::string, std::string> files;
		for (const auto& entry : std::filesystem::recursive_directory_iterator(root))
		{
			if (entry.is_regular_file())
				files[std::filesystem::relative(entry.path(), root).generic_string()] = ReadAll(entry.path());
		}
		return files;
	}

	std::string ReleaseZip(const update::Manifest& manifest, const std::map<std::string, std::string>& files)
	{
		mz_zip_archive archive{};
		mz_zip_writer_init_heap(&archive, 0, 0);
		for (const auto& [name, bytes] : files)
			mz_zip_writer_add_mem(&archive, name.c_str(), bytes.data(), bytes.size(), static_cast<mz_uint>(MZ_BEST_SPEED));
		auto text = update::FormatManifest(manifest);
		auto name = (update::UpdaterDirectory(manifest.kind) / std::string(update::ManifestName)).generic_string();
		mz_zip_writer_add_mem(&archive, name.c_str(), text.data(), text.size(), static_cast<mz_uint>(MZ_BEST_SPEED));
		void* data = nullptr;
		std::size_t size = 0;
		mz_zip_writer_finalize_heap_archive(&archive, &data, &size);
		std::string zip(static_cast<const char*>(data), size);
		mz_free(data);
		mz_zip_writer_end(&archive);
		return zip;
	}

	TEST(UpdateFuzz, ManifestsNeverLetAPathOut)
	{
		auto random = Random(1);
		update::Manifest manifest{.release = 2026121101, .kind = update::Kind::Win64Client,
			.files = {"bin/win64/gmx.dll", "bin/win64/launcher.dll", "bin/win64/gmx_updater.exe"}};
		auto text = update::FormatManifest(manifest);
		int parsed = 0;
		for (int i = 0; i < 20000; ++i)
		{
			auto mutated = Mutate(text, random);
			auto result = update::ParseManifest(mutated);
			if (!result)
				continue;
			++parsed;
			for (const auto& file : result->files)
			{
				ASSERT_TRUE(update::SafePath(file)) << file;
				// a path below the root however it's read
				std::filesystem::path asPath(std::u8string(file.begin(), file.end()));
				ASSERT_FALSE(asPath.is_absolute()) << file;
				ASSERT_FALSE(asPath.has_root_name()) << file;
				for (const auto& part : asPath)
					ASSERT_TRUE(part != ".." && part != ".") << file;
			}
		}
		EXPECT_GT(parsed, 0);
	}

	TEST(UpdateFuzz, SafePathAcceptsOnlyPlainRelativePaths)
	{
		auto random = Random(2);
		const std::string alphabet = "ab./\\:\0 ";
		for (int i = 0; i < 50000; ++i)
		{
			std::string path;
			for (int n = static_cast<int>(random() % 12); n > 0; --n)
				path += alphabet[random() % alphabet.size()];
			if (!update::SafePath(path))
				continue;
			std::filesystem::path parsed(path);
			ASSERT_FALSE(parsed.is_absolute()) << path;
			ASSERT_FALSE(parsed.has_root_name()) << path;
			for (const auto& part : parsed)
				ASSERT_TRUE(part != ".." && part != "." && !part.empty()) << path;
		}
	}

	TEST(UpdateFuzz, RequestsParseOrRefuse)
	{
		auto random = Random(3);
		update::Request request{.pid = 4242, .relaunch = true, .exe = "C:/Games/GarrysMod/gmod.exe", .directory = "C:/Games/GarrysMod",
			.commandLine = "gmod.exe -gmx +connect 1.2.3.4"};
		auto text = update::FormatRequest(request);
		for (int i = 0; i < 20000; ++i)
		{
			auto result = update::ParseRequest(Mutate(text, random));
			if (result && result->relaunch)
			{
				ASSERT_FALSE(result->exe.empty());
			}
		}
	}

	// A damaged release never half-installs: it's put in whole, or the install is left exactly as it was
	TEST(UpdateFuzz, DamagedReleasesLeaveTheInstallAsItWas)
	{
		auto random = Random(4);
		TempFolder root, downloads;
		std::map<std::string, std::string> firstFiles{{"ghostinj.dll", std::string(3000, 'a')}, {"gmx_updater.exe", "updater 1"}};
		update::Manifest first{.release = 2026121101, .kind = update::Kind::Win64Dedicated, .files = {"ghostinj.dll", "gmx_updater.exe"}};
		auto zipPath = downloads.Path() / "release.zip";
		std::ofstream(zipPath, std::ios::binary) << ReleaseZip(first, firstFiles);
		update::ApplyOptions options{.root = root.Path(), .zip = zipPath, .kind = update::Kind::Win64Dedicated};
		ASSERT_TRUE(update::ApplyRelease(options));

		std::map<std::string, std::string> nextFiles{{"ghostinj.dll", std::string(5000, 'b')}, {"gmx_updater.exe", "updater 2"},
			{"extra/thing.dat", "new"}};
		update::Manifest next{.release = 2026121201, .kind = update::Kind::Win64Dedicated,
			.files = {"ghostinj.dll", "gmx_updater.exe", "extra/thing.dat"}};
		auto good = ReleaseZip(next, nextFiles);
		int refused = 0;
		for (int i = 0; i < 300; ++i)
		{
			auto before = Snapshot(root.Path());
			std::ofstream(zipPath, std::ios::binary | std::ios::trunc) << Mutate(good, random);
			auto result = update::ApplyRelease(options);
			auto after = Snapshot(root.Path());
			for (const auto& [name, bytes] : after)
			{
				ASSERT_FALSE(name.ends_with(".gmxnew")) << name;
				ASSERT_FALSE(name.ends_with(".gmxold")) << name;
			}
			if (!result)
			{
				++refused;
				ASSERT_EQ(before, after) << "a refused release changed the install: " << result.error();
				continue;
			}
			// it put in what its manifest listed, and the manifest says so
			auto installed = update::InstalledManifest(root.Path(), update::Kind::Win64Dedicated);
			ASSERT_TRUE(installed);
			for (const auto& file : installed->files)
				ASSERT_TRUE(after.contains(file)) << file;
		}
		EXPECT_GT(refused, 0);
	}
}
