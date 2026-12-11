#include "update/apply.h"

#include "miniz.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <format>
#include <fstream>
#include <memory>
#include <set>
#include <system_error>
#include <thread>
#include <vector>

namespace gmx::update
{
	namespace
	{
		constexpr std::string_view StagedSuffix = ".gmxnew";
		constexpr std::string_view AsideSuffix = ".gmxold";
		constexpr std::string_view ClientLauncher = "bin/win64/launcher.dll";
		constexpr std::string_view ClientStockLauncher = "bin/win64/launcher_stock.dll";
		/// Antivirus and indexers hold files they've just seen for a moment
		constexpr int MoveTries = 20;
		constexpr auto MoveWait = std::chrono::milliseconds(250);

		std::string PathText(const std::filesystem::path& path)
		{
			auto text = path.u8string();
			return std::string(text.begin(), text.end());
		}

		std::filesystem::path Under(const std::filesystem::path& root, std::string_view relative)
		{
			return root / std::filesystem::path(std::u8string(relative.begin(), relative.end()));
		}

		std::filesystem::path With(std::filesystem::path path, std::string_view suffix)
		{
			path += std::filesystem::path(std::string(suffix));
			return path;
		}

		void Say(const ApplyOptions& options, std::string_view text)
		{
			if (options.say)
				options.say(text);
		}

		std::expected<void, std::string> Move(const std::filesystem::path& from, const std::filesystem::path& to)
		{
			std::error_code error;
			for (int tried = 0; tried < MoveTries; ++tried)
			{
				std::filesystem::rename(from, to, error);
				if (!error)
					return {};
				std::this_thread::sleep_for(MoveWait);
			}
			return std::unexpected(std::format("can't move {} to {}: {}", PathText(from), PathText(to), error.message()));
		}

		bool Exists(const std::filesystem::path& path)
		{
			std::error_code error;
			return std::filesystem::exists(path, error);
		}

		void RemoveQuietly(const std::filesystem::path& path)
		{
			std::error_code error;
			std::filesystem::remove(path, error);
		}

		class Zip
		{
		public:
			static std::expected<std::unique_ptr<Zip>, std::string> Open(const std::filesystem::path& path)
			{
				auto zip = std::unique_ptr<Zip>(new Zip);
				std::ifstream file(path, std::ios::binary);
				if (!file)
					return std::unexpected(std::format("can't read {}", PathText(path)));
				zip->bytes_.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
				if (!mz_zip_reader_init_mem(&zip->archive_, zip->bytes_.data(), zip->bytes_.size(), 0))
					return std::unexpected(std::format("{} isn't a zip", PathText(path)));
				zip->open_ = true;
				return zip;
			}

			~Zip()
			{
				if (open_)
					mz_zip_reader_end(&archive_);
			}

			bool Has(std::string_view name)
			{
				return Index(name) >= 0;
			}

			std::expected<std::string, std::string> Read(std::string_view name)
			{
				auto index = Index(name);
				if (index < 0)
					return std::unexpected(std::format("the release has no {}", name));
				std::size_t size = 0;
				auto* data = static_cast<char*>(mz_zip_reader_extract_to_heap(&archive_, static_cast<mz_uint>(index), &size, 0));
				if (!data)
					return std::unexpected(std::format("can't unpack {}", name));
				std::string bytes(data, size);
				mz_free(data);
				return bytes;
			}

			/// Whether the zip says a Unix tool made it executable
			bool Executable(std::string_view name)
			{
				auto index = Index(name);
				mz_zip_archive_file_stat stat{};
				if (index < 0 || !mz_zip_reader_file_stat(&archive_, static_cast<mz_uint>(index), &stat))
					return false;
				return ((stat.m_external_attr >> 16) & 0111) != 0;
			}

		private:
			Zip() = default;

			int Index(std::string_view name)
			{
				std::string terminated(name);
				return mz_zip_reader_locate_file(&archive_, terminated.c_str(), nullptr, 0);
			}

			std::vector<char> bytes_;
			mz_zip_archive archive_{};
			bool open_ = false;
		};

		std::expected<void, std::string> WriteFile(const std::filesystem::path& path, std::string_view bytes, bool executable)
		{
			std::error_code error;
			std::filesystem::create_directories(path.parent_path(), error);
			{
				std::ofstream file(path, std::ios::binary | std::ios::trunc);
				if (!file)
					return std::unexpected(std::format("can't write {}", PathText(path)));
				file.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
				if (!file)
					return std::unexpected(std::format("can't write {}", PathText(path)));
			}
#if !defined(_WIN32)
			if (executable)
				std::filesystem::permissions(path,
					std::filesystem::perms::owner_exec | std::filesystem::perms::group_exec | std::filesystem::perms::others_exec,
					std::filesystem::perm_options::add, error);
#else
			(void)executable;
#endif
			return {};
		}

		bool SameFile(const std::filesystem::path& a, const std::filesystem::path& b)
		{
			std::error_code error;
			return !a.empty() && !b.empty() && std::filesystem::equivalent(a, b, error) && !error;
		}

		/// The moves made so far, to take back
		struct Moves
		{
			std::vector<std::pair<std::filesystem::path, std::filesystem::path>> done;

			std::expected<void, std::string> Make(const std::filesystem::path& from, const std::filesystem::path& to)
			{
				if (auto moved = Move(from, to); !moved)
					return moved;
				done.emplace_back(from, to);
				return {};
			}

			void Undo()
			{
				for (auto move = done.rbegin(); move != done.rend(); ++move)
					(void)Move(move->second, move->first);
				done.clear();
			}
		};
	}

	bool IsGmxLauncher(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		if (!file)
			return false;
		std::string bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		return bytes.find("launcher_stock.") != std::string::npos;
	}

	std::optional<Manifest> InstalledManifest(const std::filesystem::path& root, Kind kind)
	{
		auto text = ReadText(root / UpdaterDirectory(kind) / std::string(ManifestName));
		if (!text)
			return std::nullopt;
		auto manifest = ParseManifest(*text);
		if (!manifest || manifest->kind != kind)
			return std::nullopt;
		return *manifest;
	}

	std::expected<Manifest, std::string> ApplyRelease(const ApplyOptions& options)
	{
		const auto& root = options.root;
		auto zip = Zip::Open(options.zip);
		if (!zip)
			return std::unexpected(zip.error());

		// the release's manifest says what kind of install it's for
		std::optional<Manifest> release;
		for (auto kind : {Kind::Win64Client, Kind::Win64Dedicated, Kind::Linux64Dedicated})
		{
			auto name = (UpdaterDirectory(kind) / std::string(ManifestName)).generic_string();
			if (!(*zip)->Has(name))
				continue;
			auto text = (*zip)->Read(name);
			if (!text)
				return std::unexpected(text.error());
			auto parsed = ParseManifest(*text);
			if (!parsed)
				return std::unexpected(std::format("the release's manifest: {}", parsed.error()));
			if (parsed->kind == kind)
				release = *parsed;
		}
		if (!release)
			return std::unexpected("the release has no manifest");
		if (options.kind && *options.kind != release->kind)
			return std::unexpected(std::format("the release is for a {} install, this is a {} one", KindName(release->kind),
				KindName(*options.kind)));
		auto kind = release->kind;
		auto installed = InstalledManifest(root, kind);

		auto updaterPath = (UpdaterDirectory(kind) / std::string(UpdaterName)).generic_string();
		auto launcher = std::find(release->files.begin(), release->files.end(), ClientLauncher) != release->files.end();
		bool stockFromLauncher = false;
		if (kind == Kind::Win64Client && launcher)
		{
			auto current = Under(root, ClientLauncher);
			stockFromLauncher = Exists(current) && !IsGmxLauncher(current);
			if (!stockFromLauncher && !Exists(Under(root, ClientStockLauncher)))
				return std::unexpected("the game's own launcher.dll is missing: verify the game's files in Steam, then run this again");
		}

		// everything beside its place first
		Say(options, std::format("Unpacking release {}", release->release));
		std::vector<std::pair<std::filesystem::path, std::filesystem::path>> staged;
		auto unstage = [&] {
			for (const auto& [from, to] : staged)
				RemoveQuietly(from);
		};
		std::optional<std::filesystem::path> newUpdater;
		for (const auto& file : release->files)
		{
			auto bytes = (*zip)->Read(file);
			if (!bytes)
			{
				unstage();
				return std::unexpected(bytes.error());
			}
			auto target = Under(root, file);
			bool executable = file == updaterPath || (*zip)->Executable(file);
			if (file == updaterPath && SameFile(target, options.runningUpdater))
			{
				// it can't replace itself while it runs: GMX swaps it in on its next start
				auto next = target.parent_path() / std::string(NewUpdaterName);
				if (auto written = WriteFile(With(next, StagedSuffix), *bytes, executable); !written)
				{
					unstage();
					return std::unexpected(written.error());
				}
				newUpdater = next;
				continue;
			}
			auto staging = With(target, StagedSuffix);
			if (auto written = WriteFile(staging, *bytes, executable); !written)
			{
				RemoveQuietly(staging);
				unstage();
				return std::unexpected(written.error());
			}
			staged.emplace_back(staging, target);
		}

		// then each takes its place, the old one aside
		Say(options, "Installing");
		Moves moves;
		auto fail = [&](const std::string& error) -> std::expected<Manifest, std::string> {
			moves.Undo();
			unstage();
			if (newUpdater)
				RemoveQuietly(With(*newUpdater, StagedSuffix));
			return std::unexpected(error);
		};
		for (const auto& [staging, target] : staged)
		{
			if (Exists(target))
			{
				if (stockFromLauncher && target == Under(root, ClientLauncher))
				{
					auto stock = Under(root, ClientStockLauncher);
					if (Exists(stock))
					{
						RemoveQuietly(With(stock, AsideSuffix));
						if (auto moved = moves.Make(stock, With(stock, AsideSuffix)); !moved)
							return fail(moved.error());
					}
					Say(options, "The game's launcher.dll becomes launcher_stock.dll");
					if (auto moved = moves.Make(target, stock); !moved)
						return fail(moved.error());
				}
				else
				{
					RemoveQuietly(With(target, AsideSuffix));
					if (auto moved = moves.Make(target, With(target, AsideSuffix)); !moved)
						return fail(moved.error());
				}
			}
			if (auto moved = moves.Make(staging, target); !moved)
				return fail(moved.error());
		}
		if (newUpdater)
		{
			RemoveQuietly(*newUpdater);
			if (auto moved = Move(With(*newUpdater, StagedSuffix), *newUpdater); !moved)
				return fail(moved.error());
		}

		// what the last release had and this one doesn't
		if (installed)
		{
			std::set<std::string> keep(release->files.begin(), release->files.end());
			for (const auto& file : installed->files)
			{
				if (keep.contains(file) || file == updaterPath)
					continue;
				Say(options, std::format("Removing {}", file));
				RemoveQuietly(Under(root, file));
			}
		}
		if (auto written = WriteText(root / UpdaterDirectory(kind) / std::string(ManifestName), FormatManifest(*release)); !written)
			return fail(written.error());
		for (const auto& [from, to] : moves.done)
		{
			if (to.filename().string().ends_with(AsideSuffix))
				RemoveQuietly(to);
		}
		return *release;
	}
}
