#include "gmx/engine/map_files_patch.h"

#include "gmx/engine/bsp_header.h"
#include "gmx/engine/chunk_streaming.h"
#include "gmx/hooking/detour.h"
#include "gmx/level/level.h"
#include "gmx/log.h"
#include "gmx/platform/module.h"
#include "gmx/platform/rtti.h"
#include "gmx/vphysics/static_objects.h"
#include "gmx/world/bsp_insert_catalog.h"
#include "gmx/world/pakfile.h"

#include "gmxbsplib.h"
#include "gmxmaplib.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace gmx::engine
{
	namespace
	{
		// IFileSystem
		constexpr const char* FileSystemVersion = "VFileSystem022";
		constexpr int AddSearchPathSlot = 7;
		constexpr int AddToTail = 1;
		constexpr int GetSearchPathSlot = 13;
		constexpr int OpenExSlot = 69;
		// IBaseFileSystem, the second base, 8 bytes into the object
		constexpr std::uint32_t BaseFileSystemOffset = 8;
		constexpr int ReadSlot = 0;
		constexpr int OpenSlot = 2;
		constexpr int CloseSlot = 3;
		/// Seek(file, position, FILESYSTEM_SEEK_HEAD)
		constexpr int SeekSlot = 4;
		constexpr int SeekHead = 0;

		constexpr int LightingLump = 8;
		constexpr int LightingHdrLump = 53;

		using OpenExFn = void* (*)(void* self, const char* name, const char* options, unsigned flags, const char* pathId, char** resolved);
		using OpenFn = void* (*)(void* self, const char* name, const char* options, const char* pathId);
		using AddSearchPathFn = void (*)(void* self, const char* path, const char* pathId, int addType);
		using GetSearchPathFn = int (*)(void* self, const char* pathId, bool packFiles, char* out, int outSize);
		using ReadFn = int (*)(void* self, void* out, int size, void* file);
		using CloseFn = void (*)(void* self, void* file);
		using SeekFn = void (*)(void* self, void* file, int position, int seekType);

		struct Converted
		{
			std::uint64_t size = 0;
			std::uint64_t hash = 0;
			std::string stockPath;
			std::shared_ptr<const world::World> world;
		};

		/// A GMX map read when it was opened, kept while its file looks the same
		struct OpenedLevel
		{
			/// Its header, game lump entries and GMX directory
			std::vector<std::uint8_t> fingerprint;
			std::chrono::steady_clock::time_point loaded;
			std::shared_ptr<const level::Level> level;
		};

		struct State
		{
			std::vector<Detour> detours;
			OpenExFn openEx = nullptr;
			OpenFn open = nullptr;
			AddSearchPathFn addSearchPath = nullptr;
			std::mutex mutex;
			std::map<std::string, Converted> converted;
			std::shared_ptr<const world::World> lastOpened;
			std::map<std::string, OpenedLevel> levels;
			std::shared_ptr<const level::Level> lastOpenedLevel;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		thread_local int raw = 0;

		template <class Fn>
		Fn Slot(void* object, int slot)
		{
			return reinterpret_cast<Fn>((*static_cast<void***>(object))[slot]);
		}

		void* BaseOf(void* fileSystem)
		{
			return static_cast<std::byte*>(fileSystem) + BaseFileSystemOffset;
		}

		void* FileSystemOf(void* base)
		{
			return static_cast<std::byte*>(base) - BaseFileSystemOffset;
		}

		std::string Lower(std::string_view text)
		{
			std::string out(text);
			std::ranges::transform(out, out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			std::ranges::replace(out, '\\', '/');
			return out;
		}

		/// The map's name for a path to a .bsp in a maps folder
		std::optional<std::string> MapNameOf(const char* path)
		{
			if (!path)
				return std::nullopt;
			auto lower = Lower(path);
			if (!lower.ends_with(".bsp"))
				return std::nullopt;
			auto slash = lower.rfind('/');
			auto folder = lower.substr(0, slash == std::string::npos ? 0 : slash);
			if (folder != "maps" && !folder.ends_with("/maps"))
				return std::nullopt;
			auto file = slash == std::string::npos ? lower : lower.substr(slash + 1);
			return file.substr(0, file.size() - 4);
		}

		std::uint64_t Hash(const std::vector<std::uint8_t>& data)
		{
			std::uint64_t hash = 14695981039346656037ull;
			for (auto b : data)
				hash = (hash ^ b) * 1099511628211ull;
			return hash;
		}

		/// The whole file if it's a GMX map, empty if it's another map, nullopt if it won't open
		std::optional<std::vector<std::uint8_t>> ReadIfGmx(void* fileSystem, const char* path, const char* pathId)
		{
			auto& state = Current();
			void* file = state.openEx(fileSystem, path, "rb", 0, pathId, nullptr);
			if (!file)
				return std::nullopt;
			auto* base = BaseOf(fileSystem);
			std::vector<std::uint8_t> data(8);
			int got = Slot<ReadFn>(base, ReadSlot)(base, data.data(), static_cast<int>(data.size()), file);
			if (got != static_cast<int>(data.size()) ||
				MapFormatOf({reinterpret_cast<const std::byte*>(data.data()), data.size()}) != MapFormat::Gmx)
			{
				Slot<CloseFn>(base, CloseSlot)(base, file);
				return std::vector<std::uint8_t>{};
			}
			constexpr int Chunk = 1 << 20;
			for (;;)
			{
				auto at = data.size();
				data.resize(at + Chunk);
				int read = Slot<ReadFn>(base, ReadSlot)(base, data.data() + at, Chunk, file);
				data.resize(at + std::max(read, 0));
				if (read < Chunk)
					break;
			}
			Slot<CloseFn>(base, CloseSlot)(base, file);
			return data;
		}

		/// size bytes from position, false if the file has fewer
		bool ReadAt(void* base, void* file, std::size_t position, std::size_t size, std::vector<std::uint8_t>& out)
		{
			out.resize(size);
			Slot<SeekFn>(base, SeekSlot)(base, file, static_cast<int>(position), SeekHead);
			return Slot<ReadFn>(base, ReadSlot)(base, out.data(), static_cast<int>(size), file) == static_cast<int>(size);
		}

		/// A GMX map's header, game lump entries and directory. Empty when the file isn't a GMX map
		std::vector<std::uint8_t> GmxFingerprint(void* base, void* file)
		{
			std::vector<std::uint8_t> header;
			if (!ReadAt(base, file, 0, sizeof(gmxmap::StockHeader), header))
				return {};
			auto probe = gmxmap::DirectoryProbeSize(header.data(), header.size());
			if (probe <= header.size())
				return {};
			gmxmap::StockHeader stock;
			std::memcpy(&stock, header.data(), sizeof(stock));
			std::vector<std::uint8_t> entries;
			auto gameAt = static_cast<std::size_t>(stock.lumps[gmxmap::StockGameLump].offset);
			if (probe <= gameAt || !ReadAt(base, file, gameAt, probe - gameAt, entries))
				return {};
			// HasDirectory wants the game lump where the header says it is
			std::vector<std::uint8_t> start(probe);
			std::memcpy(start.data(), header.data(), header.size());
			std::memcpy(start.data() + gameAt, entries.data(), entries.size());
			if (!gmxmap::HasDirectory(start.data(), start.size()))
				return {};
			std::int32_t count = 0;
			std::memcpy(&count, entries.data(), 4);
			for (std::int32_t i = 0; i < count; ++i)
			{
				gmxmap::GameLumpEntry entry;
				std::memcpy(&entry, entries.data() + 4 + static_cast<std::size_t>(i) * sizeof(entry), sizeof(entry));
				std::vector<std::uint8_t> directory;
				if (entry.id == gmxmap::DirectoryId && ReadAt(base, file, static_cast<std::size_t>(entry.offset), sizeof(gmxmap::Directory), directory))
				{
					header.insert(header.end(), entries.begin(), entries.end());
					header.insert(header.end(), directory.begin(), directory.end());
					return header;
				}
			}
			return {};
		}

		/// The world of the GMX map at path, read once while it stays the same. Nullopt when it isn't a GMX map, null when
		/// it's one GMX can't read
		std::optional<std::shared_ptr<const level::Level>> OpenLevel(void* fileSystem, const std::string& name, const char* path,
			const char* pathId)
		{
			auto& state = Current();
			void* file = state.openEx(fileSystem, path, "rb", 0, pathId, nullptr);
			if (!file)
				return std::nullopt;
			auto* base = BaseOf(fileSystem);
			auto close = [&] { Slot<CloseFn>(base, CloseSlot)(base, file); };
			auto fingerprint = GmxFingerprint(base, file);
			if (fingerprint.empty())
			{
				close();
				return std::nullopt;
			}
			auto now = std::chrono::steady_clock::now();
			{
				std::scoped_lock lock(state.mutex);
				auto known = state.levels.find(name);
				// a level in use, or one read moments ago while the map loads
				if (known != state.levels.end() && known->second.fingerprint == fingerprint &&
					(known->second.level == level::CurrentLevel() || now - known->second.loaded < std::chrono::seconds(60)))
				{
					close();
					return known->second.level;
				}
			}
			std::vector<std::uint8_t> data;
			constexpr int Chunk = 1 << 20;
			Slot<SeekFn>(base, SeekSlot)(base, file, 0, SeekHead);
			for (;;)
			{
				auto at = data.size();
				data.resize(at + Chunk);
				int read = Slot<ReadFn>(base, ReadSlot)(base, data.data() + at, Chunk, file);
				data.resize(at + std::max(read, 0));
				if (read < Chunk)
					break;
			}
			close();

			auto started = std::chrono::steady_clock::now();
			std::shared_ptr<level::Level> loaded;
			gmxmap::Map map;
			std::string error;
			if (!gmxmap::Load(data.data(), data.size(), map, &error))
				Log::Error("map {}: not a GMX map GMX can read: {}", name, error);
			else if (auto made = level::Level::Load(name, map); !made)
				Log::Error("map {}: not a GMX map GMX can read: {}", name, made.error());
			else
			{
				loaded = std::move(*made);
				if (const auto* props = vphysics::PhysicsInterfaces().surfaceProps)
				{
					loaded->ResolveSurfaces([props](const char* surface) {
						return vphysics::Virtual<vphysics::GetSurfaceIndexFn>(props, vphysics::GetSurfaceIndexSlot)(props, surface);
					});
				}
				Log::Info("map {}: GMX map, {} tiles, {} columns, {} instances, {:.1f} MB, read in {:.2f} s", name, loaded->tiles.size(),
					loaded->columns.size(), loaded->instances.size(), loaded->Bytes() / 1048576.0,
					std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
			}
			std::scoped_lock lock(state.mutex);
			state.levels[name] = OpenedLevel{std::move(fingerprint), now, loaded};
			return std::shared_ptr<const level::Level>(loaded);
		}

		/// The MOD search path's folders, in order. The list also holds VPKs
		std::vector<std::filesystem::path> ModFolders(void* fileSystem)
		{
			char paths[8192] = {};
			Slot<GetSearchPathFn>(fileSystem, GetSearchPathSlot)(fileSystem, "MOD", false, paths, sizeof(paths));
			std::string_view list(paths);
			std::vector<std::filesystem::path> folders;
			while (!list.empty())
			{
				auto end = list.find(';');
				std::filesystem::path entry(list.substr(0, end));
				std::error_code error;
				if (!entry.empty() && std::filesystem::is_directory(entry, error))
					folders.push_back(entry);
				list = end == std::string_view::npos ? std::string_view{} : list.substr(end + 1);
			}
			return folders;
		}

		std::expected<std::string, std::string> WriteStock(void* fileSystem, const std::string& name, std::uint64_t hash,
			const gmxbsp::Bytes& stock)
		{
			std::error_code error;
			auto folder = CacheFolder(fileSystem);
			std::filesystem::create_directories(folder, error);
			if (error)
				return std::unexpected(std::format("can't make {}: {}", folder.string(), error.message()));
			// named by content, so a copy the engine has open is never rewritten
			auto path = folder / std::format("{}_{:016x}.bsp", name, hash);
			if (std::filesystem::file_size(path, error) == stock.size() && !error)
				return path.string();
			auto temporary = path;
			temporary += ".part";
			{
				std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
				out.write(reinterpret_cast<const char*>(stock.data()), static_cast<std::streamsize>(stock.size()));
				if (!out)
					return std::unexpected(std::format("can't write {}", temporary.string()));
			}
			std::filesystem::rename(temporary, path, error);
			if (error)
				return std::unexpected(std::format("can't write {}: {}", path.string(), error.message()));
			return path.string();
		}

		/// The map's brushwork lump as a stock map in the cache, known as <map>.brushwork. Nothing when it has none
		std::expected<void, std::string> WriteBrushwork(void* fileSystem, const std::string& name, const gmxbsp::Bytes& lump)
		{
			if (lump.empty())
				return {};
			gmxbsp::Map map;
			std::string error;
			if (!gmxbsp::LoadMemory(lump.data(), lump.size(), map, &error))
				return std::unexpected(std::format("not a GMX BSP GMX can read: {}", error));
			for (auto& part : map.stock)
				part.compressed = false;
			gmxbsp::Bytes stock;
			if (!gmxbsp::NarrowToStock(map, false, stock, &error))
				return std::unexpected(std::format("doesn't fit the engine's stock layouts: {}", error));
			auto brushwork = world::BrushworkMapName(name);
			auto path = WriteStock(fileSystem, brushwork, Hash(lump), stock);
			if (!path)
				return std::unexpected(path.error());
			world::RegisterMapFile(brushwork, *path);
			Log::Info("map {}: brushwork is {}", name, *path);
			return {};
		}

		std::optional<Converted> Convert(void* fileSystem, const std::string& name, const std::vector<std::uint8_t>& data,
			std::uint64_t hash)
		{
			gmxbsp::Map map;
			std::string error;
			if (!gmxbsp::LoadMemory(data.data(), data.size(), map, &error))
			{
				Log::Error("map {}: not a GMX map GMX can read: {}", name, error);
				return std::nullopt;
			}
			for (auto& lump : map.stock)
				lump.compressed = false;
			// a map without lighting data is drawn fullbright, models and all (the engine sets mat_fullbright when
			// worldbrushdata_t::lightdata is null, engine.dll 0x1801112a4 in 2026.09.17). A world's lit faces can all be its
			// BSP-inserts' and its ground's, which GMX lights
			if (map.stock[LightingLump].data.empty() && map.stock[LightingHdrLump].data.empty())
				map.stock[LightingLump].data.assign(4, 0);
			gmxbsp::Bytes stock;
			if (!gmxbsp::NarrowToStock(map, false, stock, &error))
			{
				Log::Error("map {}: doesn't fit the engine's stock layouts: {}", name, error);
				return std::nullopt;
			}
			auto path = WriteStock(fileSystem, name, hash, stock);
			if (!path)
			{
				Log::Error("map {}: {}", name, path.error());
				return std::nullopt;
			}
			if (auto brushwork = WriteBrushwork(fileSystem, name, map.gmxLumps[gmxbsp::BrushworkLump].data); !brushwork)
				Log::Error("map {}: brushwork: {}", name, brushwork.error());

			Converted converted{data.size(), hash, *path, nullptr};
			std::vector<std::filesystem::path> mapFolders;
			for (const auto& folder : ModFolders(fileSystem))
				mapFolders.push_back(folder / "maps");
			SetMapFolders(mapFolders);
			world::MapFolderCatalog bspInserts(std::move(mapFolders));
			if (auto world = world::WorldOf(name, map, &bspInserts))
				converted.world = std::move(*world);
			else
				Log::Warning("map {}: no world: {}", name, world.error());
			Log::Info("map {}: GMX map, the engine reads its stock copy {}", name, *path);
			return converted;
		}

		/// Where the engine should open a map file instead, if it's a GMX map
		std::optional<std::string> Redirect(void* fileSystem, const char* path, const char* pathId)
		{
			auto name = MapNameOf(path);
			if (!name || raw > 0)
				return std::nullopt;
			if (auto file = world::RegisteredMapFile(*name))
				return file->string();
			auto& state = Current();
			// a GMX map is a stock map the engine reads as it is
			if (auto level = OpenLevel(fileSystem, *name, path, pathId))
			{
				std::scoped_lock lock(state.mutex);
				state.lastOpenedLevel = std::move(*level);
				state.lastOpened.reset();
				return std::nullopt;
			}
			auto data = ReadIfGmx(fileSystem, path, pathId);
			if (!data || data->empty())
			{
				std::scoped_lock lock(state.mutex);
				if (data)
				{
					state.lastOpened.reset();
					state.lastOpenedLevel.reset();
				}
				return std::nullopt;
			}

			auto hash = Hash(*data);
			std::scoped_lock lock(state.mutex);
			auto known = state.converted.find(*name);
			if (known == state.converted.end() || known->second.size != data->size() || known->second.hash != hash)
			{
				auto converted = Convert(fileSystem, *name, *data, hash);
				if (!converted)
					return std::nullopt;
				known = state.converted.insert_or_assign(*name, std::move(*converted)).first;
			}
			state.lastOpened = known->second.world;
			state.lastOpenedLevel.reset();
			return known->second.stockPath;
		}

		void* OpenExHook(void* self, const char* name, const char* options, unsigned flags, const char* pathId, char** resolved)
		{
			auto& state = Current();
			if (auto stock = Redirect(self, name, pathId))
				return state.openEx(self, stock->c_str(), options, flags, nullptr, resolved);
			return state.openEx(self, name, options, flags, pathId, resolved);
		}

		void* OpenHook(void* self, const char* name, const char* options, const char* pathId)
		{
			auto& state = Current();
			if (auto stock = Redirect(FileSystemOf(self), name, pathId))
				return state.open(self, stock->c_str(), options, nullptr);
			return state.open(self, name, options, pathId);
		}

		void AddSearchPathHook(void* self, const char* path, const char* pathId, int addType)
		{
			auto& state = Current();
			if (auto stock = Redirect(self, path, nullptr))
			{
				Log::Info("map files: {} searched as {}", path, *stock);
				return state.addSearchPath(self, stock->c_str(), pathId, addType);
			}
			state.addSearchPath(self, path, pathId, addType);
		}
	}

	std::filesystem::path CacheFolder(void* fileSystem)
	{
		auto folders = ModFolders(fileSystem);
		// not a maps folder: the stock copies aren't maps to redirect themselves
		return (folders.empty() ? std::filesystem::path{} : folders.front()) / "cache" / "gmx";
	}

	namespace
	{
		void* GameFileSystem()
		{
			using CreateInterfaceFn = void* (*)(const char* name, int* code);
			auto module = platform::FindLoadedModule("filesystem_stdio.dll");
			auto create = module ? reinterpret_cast<CreateInterfaceFn>(platform::FindExport(*module, "CreateInterface")) : nullptr;
			return create ? create(FileSystemVersion, nullptr) : nullptr;
		}
	}

	std::optional<std::filesystem::path> GameCacheFolder()
	{
		auto* fileSystem = GameFileSystem();
		if (!fileSystem)
			return std::nullopt;
		return CacheFolder(fileSystem);
	}

	void MountBspInsertPakfile(const std::string& map, const std::filesystem::path& file)
	{
		static std::mutex mutex;
		static std::set<std::string, std::less<>> mounted;
		std::scoped_lock lock(mutex);
		if (!mounted.insert(map).second)
			return;

		auto* fileSystem = GameFileSystem();
		if (!fileSystem)
		{
			Log::Warning("insert {}: no file system for its pakfile", map);
			return;
		}
		auto lump = world::StockMapPakfileOf(file);
		if (!lump)
		{
			Log::Warning("insert {}: pakfile not read: {}", map, lump.error());
			return;
		}
		if (lump->empty())
			return;
		auto folder = world::UnpackPakfile(map, *lump, CacheFolder(fileSystem) / "inserts");
		if (!folder)
		{
			Log::Warning("insert {}: pakfile not unpacked: {}", map, folder.error());
			return;
		}
		Slot<AddSearchPathFn>(fileSystem, AddSearchPathSlot)(fileSystem, folder->string().c_str(), "GAME", AddToTail);
		Log::Info("insert {}: pakfile searched in {}", map, folder->string());
	}

	RawMapFiles::RawMapFiles()
	{
		++raw;
	}

	RawMapFiles::~RawMapFiles()
	{
		--raw;
	}

	std::shared_ptr<const world::World> LastOpenedWorld()
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		return state.lastOpened;
	}

	std::shared_ptr<const level::Level> LastOpenedLevel()
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		return state.lastOpenedLevel;
	}

	std::expected<void, std::string> MapFilesPatch::Apply(const ModuleImage& image)
	{
		auto primary = platform::FindVTable(image, "CFileSystem_Stdio");
		if (!primary)
			return std::unexpected(primary.error());
		auto base = platform::FindVTable(image, "CFileSystem_Stdio", BaseFileSystemOffset);
		if (!base)
			return std::unexpected(base.error());

		auto& state = Current();
		for (auto [target, hook, original] : {
				 std::tuple{(*primary)[OpenExSlot], reinterpret_cast<void*>(&OpenExHook), reinterpret_cast<void**>(&state.openEx)},
				 std::tuple{(*base)[OpenSlot], reinterpret_cast<void*>(&OpenHook), reinterpret_cast<void**>(&state.open)},
				 std::tuple{(*primary)[AddSearchPathSlot], reinterpret_cast<void*>(&AddSearchPathHook),
					 reinterpret_cast<void**>(&state.addSearchPath)},
			 })
		{
			auto detour = Detour::Create(reinterpret_cast<void*>(target), hook);
			if (!detour)
			{
				state.detours.clear();
				return std::unexpected(detour.error());
			}
			*original = detour->Original<void*>();
			state.detours.push_back(std::move(*detour));
		}
		// stock can't load a GMX map, so this changes nothing for stock play
		for (auto& detour : state.detours)
		{
			if (auto enabled = detour.EnableAlways(); !enabled)
			{
				state.detours.clear();
				return enabled;
			}
		}
		return {};
	}
}
