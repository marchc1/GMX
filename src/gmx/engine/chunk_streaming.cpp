#include "gmx/engine/chunk_streaming.h"

#include "gmx/engine/island_collision.h"
#include "gmx/log.h"
#include "gmx/world/island_catalog.h"
#include "gmx/world/world.h"

#include <atomic>
#include <chrono>
#include <map>
#include <mutex>
#include <set>
#include <string>

namespace gmx::engine
{
	namespace
	{
		struct Loaded
		{
			std::shared_ptr<const world::World> world;
			std::shared_ptr<const world::ChunkSnapshot> chunks;
		};

		using Clock = std::chrono::steady_clock;
		constexpr auto ViewerTimeout = std::chrono::seconds(1);

		struct Viewer
		{
			math::Vector3d position;
			Clock::time_point seen;
		};

		struct State
		{
			std::mutex mutex;
			std::vector<std::filesystem::path> mapFolders;
			std::map<const void*, Viewer> viewers;

			// main thread
			std::shared_ptr<const world::World> world;
			std::unique_ptr<IslandPieces> pieces;
			std::unique_ptr<world::ChunkTable> table;
			std::set<std::string> reported;

			std::atomic<std::shared_ptr<const Loaded>> loaded;
		};

		State& Current()
		{
			static State state;
			return state;
		}
	}

	void SetMapFolders(std::vector<std::filesystem::path> folders)
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		state.mapFolders = std::move(folders);
	}

	void SetViewer(const void* viewer, const math::Vector3d& position)
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		state.viewers[viewer] = {position, Clock::now()};
	}

	void UpdateChunks()
	{
		auto& state = Current();
		std::vector<math::Vector3d> viewers;
		std::vector<std::filesystem::path> folders;
		{
			std::scoped_lock lock(state.mutex);
			auto now = Clock::now();
			std::erase_if(state.viewers, [&](const auto& entry) { return now - entry.second.seen > ViewerTimeout; });
			for (const auto& [key, viewer] : state.viewers)
				viewers.push_back(viewer.position);
			folders = state.mapFolders;
		}

		auto world = world::CurrentWorld();
		if (world != state.world)
		{
			state.table.reset();
			state.pieces.reset();
			state.world = world;
			state.reported.clear();
			if (world)
			{
				state.pieces = std::make_unique<IslandPieces>(std::move(folders));
				state.table = std::make_unique<world::ChunkTable>(world, *state.pieces);
			}
			state.loaded.store(nullptr);
		}
		// islands load with the engine's map loader, which can't nest in a level load
		if (!state.table || MapLoading())
			return;

		state.table->Update(viewers, world->range, world->chunkSize);
		for (const auto& [id, why] : state.table->Failures())
		{
			if (state.reported.insert(id).second)
				Log::Warning("island {}: not loaded: {}", id, why);
		}
		auto chunks = state.table->Snapshot();
		auto loaded = state.loaded.load();
		if (!loaded || loaded->chunks != chunks)
			state.loaded.store(std::make_shared<const Loaded>(Loaded{world, std::move(chunks)}));
	}

	std::expected<std::filesystem::path, std::string> IslandMapPath(std::string_view map)
	{
		auto& state = Current();
		std::vector<std::filesystem::path> folders;
		{
			std::scoped_lock lock(state.mutex);
			folders = state.mapFolders;
		}
		return world::MapFolderCatalog(std::move(folders)).PathOf(map);
	}

	std::shared_ptr<const world::ChunkSnapshot> LoadedChunks()
	{
		auto loaded = Current().loaded.load();
		if (!loaded || loaded->world != world::CurrentWorld())
			return nullptr;
		return loaded->chunks;
	}
}
