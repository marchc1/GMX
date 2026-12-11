#include "update/apply.h"
#include "update/update_files.h"

#include "miniz.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>

namespace update = gmx::update;

namespace
{
	/// A folder of its own under the temporary directory, gone afterwards
	class TempFolder
	{
	public:
		TempFolder()
		{
			// tests run in parallel processes
			std::random_device random;
			path_ = std::filesystem::temp_directory_path() / ("gmx_update_test_" + std::to_string(random()) + std::to_string(random()));
			std::filesystem::remove_all(path_);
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

	void Write(const std::filesystem::path& path, const std::string& text)
	{
		std::filesystem::create_directories(path.parent_path());
		std::ofstream(path, std::ios::binary) << text;
	}

	std::string Read(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		return std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
	}

	/// A release zip: its files, and a manifest listing them and the missing ones too
	void MakeRelease(const std::filesystem::path& zip, update::Kind kind, std::uint32_t release, const std::map<std::string, std::string>& files,
		const std::vector<std::string>& missing = {})
	{
		update::Manifest manifest{.release = release, .kind = kind};
		for (const auto& [name, bytes] : files)
			manifest.files.push_back(name);
		mz_zip_archive archive{};
		ASSERT_TRUE(mz_zip_writer_init_heap(&archive, 0, 0));
		auto add = [&](const std::string& name, const std::string& bytes) {
			ASSERT_TRUE(mz_zip_writer_add_mem(&archive, name.c_str(), bytes.data(), bytes.size(), static_cast<mz_uint>(MZ_BEST_SPEED)));
		};
		for (const auto& [name, bytes] : files)
			add(name, bytes);
		for (const auto& name : missing)
			manifest.files.push_back(name);
		add((update::UpdaterDirectory(kind) / std::string(update::ManifestName)).generic_string(), update::FormatManifest(manifest));
		void* data = nullptr;
		std::size_t size = 0;
		ASSERT_TRUE(mz_zip_writer_finalize_heap_archive(&archive, &data, &size));
		std::ofstream(zip, std::ios::binary).write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
		mz_zip_writer_end(&archive);
	}

	std::expected<update::Manifest, std::string> Apply(const std::filesystem::path& root, const std::filesystem::path& zip,
		std::optional<update::Kind> kind, const std::filesystem::path& running = {})
	{
		update::ApplyOptions options;
		options.root = root;
		options.zip = zip;
		options.kind = kind;
		options.runningUpdater = running;
		return update::ApplyRelease(options);
	}

	bool Leftovers(const std::filesystem::path& root)
	{
		for (const auto& entry : std::filesystem::recursive_directory_iterator(root))
		{
			auto name = entry.path().filename().string();
			if (name.ends_with(".gmxnew") || name.ends_with(".gmxold"))
				return true;
		}
		return false;
	}

	TEST(UpdateFiles, ManifestRoundTrips)
	{
		update::Manifest manifest{.release = 2026121101, .kind = update::Kind::Win64Client, .files = {"bin/win64/gmx.dll", "bin/win64/launcher.dll"}};
		auto parsed = update::ParseManifest(update::FormatManifest(manifest));
		ASSERT_TRUE(parsed) << parsed.error();
		EXPECT_EQ(parsed->release, 2026121101u);
		EXPECT_EQ(parsed->kind, update::Kind::Win64Client);
		EXPECT_EQ(parsed->files, manifest.files);
	}

	TEST(UpdateFiles, ManifestRefusesPathsOutOfTheInstall)
	{
		for (const char* bad : {"../evil.dll", "/etc/passwd", "bin\\win64\\gmx.dll", "C:/x.dll", "bin//gmx.dll", "bin/./gmx.dll", "bin/"})
		{
			auto text = std::string("gmx-manifest 1\nrelease 1\nkind win64-client\nfile ") + bad + "\n";
			EXPECT_FALSE(update::ParseManifest(text)) << bad;
		}
		EXPECT_FALSE(update::ParseManifest("release 1\nkind win64-client\n"));
		EXPECT_FALSE(update::ParseManifest("gmx-manifest 1\nrelease 1\n"));
	}

	TEST(UpdateFiles, RequestRoundTrips)
	{
		update::Request request{.pid = 1234, .relaunch = true, .exe = "C:/Games/GarrysMod/gmod.exe", .directory = "C:/Games/GarrysMod",
			.commandLine = "\"C:\\Games\\GarrysMod\\gmod.exe\" -gmx +connect 1.2.3.4"};
		auto parsed = update::ParseRequest(update::FormatRequest(request));
		ASSERT_TRUE(parsed) << parsed.error();
		EXPECT_EQ(parsed->pid, 1234u);
		EXPECT_TRUE(parsed->relaunch);
		EXPECT_EQ(parsed->exe, request.exe);
		EXPECT_EQ(parsed->directory, request.directory);
		EXPECT_EQ(parsed->commandLine, request.commandLine);
	}

	TEST(ApplyRelease, InstallsIntoAFreshServer)
	{
		TempFolder root, downloads;
		auto zip = downloads.Path() / "release.zip";
		MakeRelease(zip, update::Kind::Win64Dedicated, 2026121101, {{"ghostinj.dll", "gmx 1"}, {"gmx_updater.exe", "updater 1"}});
		Write(root.Path() / "srcds_win64.exe", "srcds");
		auto applied = Apply(root.Path(), zip, update::Kind::Win64Dedicated);
		ASSERT_TRUE(applied) << applied.error();
		EXPECT_EQ(Read(root.Path() / "ghostinj.dll"), "gmx 1");
		EXPECT_EQ(Read(root.Path() / "gmx_updater.exe"), "updater 1");
		EXPECT_EQ(Read(root.Path() / "srcds_win64.exe"), "srcds");
		auto installed = update::InstalledManifest(root.Path(), update::Kind::Win64Dedicated);
		ASSERT_TRUE(installed);
		EXPECT_EQ(installed->release, 2026121101u);
		EXPECT_FALSE(Leftovers(root.Path()));
	}

	TEST(ApplyRelease, RemovesWhatTheNewReleaseDropped)
	{
		TempFolder root, downloads;
		auto first = downloads.Path() / "first.zip";
		auto second = downloads.Path() / "second.zip";
		MakeRelease(first, update::Kind::Linux64Dedicated, 2026121101, {{"ghostinj64.dll", "gmx 1"}, {"gmx_old.so", "old"}});
		MakeRelease(second, update::Kind::Linux64Dedicated, 2026121201, {{"ghostinj64.dll", "gmx 2"}, {"gmx_new.so", "new"}});
		Write(root.Path() / "addon.so", "someone else's");
		ASSERT_TRUE(Apply(root.Path(), first, std::nullopt));
		ASSERT_TRUE(Apply(root.Path(), second, std::nullopt));
		EXPECT_EQ(Read(root.Path() / "ghostinj64.dll"), "gmx 2");
		EXPECT_EQ(Read(root.Path() / "gmx_new.so"), "new");
		EXPECT_FALSE(std::filesystem::exists(root.Path() / "gmx_old.so"));
		EXPECT_EQ(Read(root.Path() / "addon.so"), "someone else's");
	}

	TEST(ApplyRelease, TheGamesLauncherBecomesTheStockOne)
	{
		TempFolder root, downloads;
		auto zip = downloads.Path() / "release.zip";
		MakeRelease(zip, update::Kind::Win64Client, 2026121101,
			{{"bin/win64/launcher.dll", "gmx launcher forwards to launcher_stock.CreateInterface"}, {"bin/win64/gmx.dll", "gmx"}});
		Write(root.Path() / "bin/win64/launcher.dll", "valve launcher, new");
		Write(root.Path() / "bin/win64/launcher_stock.dll", "valve launcher, old");
		auto applied = Apply(root.Path(), zip, update::Kind::Win64Client);
		ASSERT_TRUE(applied) << applied.error();
		EXPECT_EQ(Read(root.Path() / "bin/win64/launcher_stock.dll"), "valve launcher, new");
		EXPECT_TRUE(update::IsGmxLauncher(root.Path() / "bin/win64/launcher.dll"));
		EXPECT_FALSE(Leftovers(root.Path()));

		// installed again over itself, the stock one stays
		ASSERT_TRUE(Apply(root.Path(), zip, update::Kind::Win64Client));
		EXPECT_EQ(Read(root.Path() / "bin/win64/launcher_stock.dll"), "valve launcher, new");
	}

	TEST(ApplyRelease, NeedsTheGamesOwnLauncher)
	{
		TempFolder root, downloads;
		auto zip = downloads.Path() / "release.zip";
		MakeRelease(zip, update::Kind::Win64Client, 2026121101, {{"bin/win64/launcher.dll", "launcher_stock.CreateInterface"}});
		Write(root.Path() / "bin/win64/launcher.dll", "launcher_stock.CreateInterface, an older one");
		EXPECT_FALSE(Apply(root.Path(), zip, update::Kind::Win64Client));
		EXPECT_EQ(Read(root.Path() / "bin/win64/launcher.dll"), "launcher_stock.CreateInterface, an older one");
	}

	TEST(ApplyRelease, ABrokenReleaseChangesNothing)
	{
		TempFolder root, downloads;
		auto good = downloads.Path() / "good.zip";
		auto broken = downloads.Path() / "broken.zip";
		MakeRelease(good, update::Kind::Win64Dedicated, 2026121101, {{"ghostinj.dll", "gmx 1"}, {"gmx_updater.exe", "updater 1"}});
		MakeRelease(broken, update::Kind::Win64Dedicated, 2026121201, {{"ghostinj.dll", "gmx 2"}}, {"missing.dll"});
		ASSERT_TRUE(Apply(root.Path(), good, std::nullopt));
		auto applied = Apply(root.Path(), broken, std::nullopt);
		EXPECT_FALSE(applied);
		EXPECT_EQ(Read(root.Path() / "ghostinj.dll"), "gmx 1");
		EXPECT_EQ(update::InstalledManifest(root.Path(), update::Kind::Win64Dedicated)->release, 2026121101u);
		EXPECT_FALSE(Leftovers(root.Path()));
	}

	TEST(ApplyRelease, RefusesAnotherKindsRelease)
	{
		TempFolder root, downloads;
		auto zip = downloads.Path() / "release.zip";
		MakeRelease(zip, update::Kind::Linux64Dedicated, 2026121101, {{"ghostinj64.dll", "gmx"}});
		EXPECT_FALSE(Apply(root.Path(), zip, update::Kind::Win64Dedicated));
		EXPECT_FALSE(std::filesystem::exists(root.Path() / "ghostinj64.dll"));
	}

	TEST(ApplyRelease, TheRunningUpdaterComesInUnderItsNewName)
	{
		TempFolder root, downloads;
		auto zip = downloads.Path() / "release.zip";
		MakeRelease(zip, update::Kind::Win64Dedicated, 2026121101, {{"ghostinj.dll", "gmx"}, {std::string(update::UpdaterName), "updater 2"}});
		auto running = root.Path() / std::string(update::UpdaterName);
		Write(running, "updater 1");
		auto applied = Apply(root.Path(), zip, std::nullopt, running);
		ASSERT_TRUE(applied) << applied.error();
		EXPECT_EQ(Read(running), "updater 1");
		EXPECT_EQ(Read(root.Path() / std::string(update::NewUpdaterName)), "updater 2");
	}
}
