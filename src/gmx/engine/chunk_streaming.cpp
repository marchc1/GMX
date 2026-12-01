#include "gmx/engine/chunk_streaming.h"

#include "gmx/engine/bsp_insert_collision.h"
#include "gmx/log.h"
#include "gmx/world/bsp_insert_catalog.h"
#include "gmx/world/bsp_insert_generators.h"
#include "gmx/world/world.h"

#include <algorithm>
#include <atomic>
#include <format>
#include <utility>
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

		/// A BSP-insert placed while the map runs
		struct Placed
		{
			world::BspInsertPlacement placement;
			std::shared_ptr<const world::CollisionPiece> piece;
			bool failed = false;
		};

		struct State
		{
			std::mutex mutex;
			std::vector<std::filesystem::path> mapFolders;
			std::map<const void*, Viewer> viewers;
			std::map<const void*, Viewer> colliders;

			// main thread
			std::shared_ptr<const world::World> world;
			std::unique_ptr<BspInsertPieces> pieces;
			std::unique_ptr<world::ChunkTable> table;
			std::set<std::string> reported;
			std::map<std::string, Placed, std::less<>> placed;
			/// Placed changed since the snapshot was last made
			bool placedChanged = false;
			std::shared_ptr<const world::ChunkSnapshot> tableSnapshot;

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

	void SetCollider(const void* collider, const math::Vector3d& position)
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		state.colliders[collider] = {position, Clock::now()};
	}

	void UpdateChunks()
	{
		auto& state = Current();
		std::vector<math::Vector3d> viewers;
		std::vector<math::Vector3d> colliders;
		std::vector<std::filesystem::path> folders;
		{
			std::scoped_lock lock(state.mutex);
			auto now = Clock::now();
			std::erase_if(state.viewers, [&](const auto& entry) { return now - entry.second.seen > ViewerTimeout; });
			std::erase_if(state.colliders, [&](const auto& entry) { return now - entry.second.seen > ViewerTimeout; });
			for (const auto& [key, viewer] : state.viewers)
				viewers.push_back(viewer.position);
			for (const auto& [key, collider] : state.colliders)
				colliders.push_back(collider.position);
			folders = state.mapFolders;
		}

		auto world = world::CurrentWorld();
		if (world != state.world)
		{
			state.table.reset();
			state.placed.clear();
			state.tableSnapshot.reset();
			state.pieces.reset();
			state.world = world;
			state.reported.clear();
			if (world)
			{
				state.pieces = std::make_unique<BspInsertPieces>(std::move(folders));
				state.table = std::make_unique<world::ChunkTable>(world, *state.pieces);
			}
			state.loaded.store(nullptr);
		}
		// BSP-inserts load with the engine's map loader, which can't nest in a level load
		if (!state.table || MapLoading())
			return;

		state.table->Update(viewers, world->range, world->chunkSize, colliders, world->chunkSize);
		for (const auto& [id, why] : state.table->Failures())
		{
			if (state.reported.insert(id).second)
				Log::Warning("insert {}: not loaded: {}", id, why);
		}
		auto table = state.table->Snapshot();

		// placed BSP-inserts near a viewer have their pieces, as chunks there would
		bool changed = std::exchange(state.placedChanged, false) || table != state.tableSnapshot;
		for (auto& [id, placed] : state.placed)
		{
			bool near = std::ranges::any_of(viewers, [&](const auto& viewer) {
				return world::DistanceTo(placed.placement.bounds, viewer) <= world->range + world->chunkSize;
			});
			if (near && !placed.piece && !placed.failed)
			{
				auto piece = state.pieces->BspInsertCollision(placed.placement);
				if (piece)
					placed.piece = std::move(*piece);
				else
				{
					placed.failed = true;
					Log::Warning("insert {}: not loaded: {}", id, piece.error());
				}
				changed = true;
			}
			else if (!near && placed.piece)
			{
				placed.piece.reset();
				changed = true;
			}
		}
		if (!changed)
			return;
		state.tableSnapshot = table;
		auto chunks = table;
		if (std::ranges::any_of(state.placed, [](const auto& entry) { return entry.second.piece != nullptr; }))
		{
			auto merged = std::make_shared<world::ChunkSnapshot>(table ? *table : world::ChunkSnapshot{});
			for (const auto& [id, placed] : state.placed)
			{
				if (placed.piece)
					merged->pieces.push_back(placed.piece);
			}
			chunks = std::move(merged);
		}
		state.loaded.store(std::make_shared<const Loaded>(Loaded{world, std::move(chunks)}));
	}

	std::expected<std::filesystem::path, std::string> BspInsertMapPath(std::string_view map)
	{
		auto& state = Current();
		std::vector<std::filesystem::path> folders;
		{
			std::scoped_lock lock(state.mutex);
			folders = state.mapFolders;
		}
		return world::MapFolderCatalog(std::move(folders)).PathOf(map);
	}

	std::vector<std::string> BspInsertMapNames()
	{
		auto& state = Current();
		std::vector<std::filesystem::path> folders;
		{
			std::scoped_lock lock(state.mutex);
			folders = state.mapFolders;
		}
		return world::MapFolderCatalog(std::move(folders)).MapNames();
	}

	std::expected<partition::Bounds, std::string> BspInsertMapBounds(std::string_view map)
	{
		auto& state = Current();
		std::vector<std::filesystem::path> folders;
		{
			std::scoped_lock lock(state.mutex);
			folders = state.mapFolders;
		}
		return world::MapFolderCatalog(std::move(folders)).BoundsOf(map);
	}

	std::expected<void, std::string> PlaceBspInsert(const std::string& id, std::string_view map, const math::Vector3d& origin,
		int quarterTurns)
	{
		auto& state = Current();
		if (!world::CurrentWorld())
			return std::unexpected("not on a GMX world");
		if (id.empty())
			return std::unexpected("no id");
		if (quarterTurns < 0 || quarterTurns > 3)
			return std::unexpected(std::format("turns {} isn't 0, 1, 2 or 3", quarterTurns));
		if (state.placed.contains(id))
			return {};
		auto local = BspInsertMapBounds(map);
		if (!local)
			return std::unexpected(local.error());
		world::BspInsertPlacement placement{id, std::string(map), origin, quarterTurns, world::PlacedBounds(*local, origin, quarterTurns)};
		state.placed.emplace(id, Placed{std::move(placement), nullptr, false});
		state.placedChanged = true;
		return {};
	}

	bool RemoveBspInsert(std::string_view id)
	{
		auto& state = Current();
		auto it = state.placed.find(id);
		if (it == state.placed.end())
			return false;
		state.placed.erase(it);
		state.placedChanged = true;
		return true;
	}

	void ClearBspInserts()
	{
		auto& state = Current();
		if (state.placed.empty())
			return;
		state.placed.clear();
		state.placedChanged = true;
	}

	std::vector<world::BspInsertPlacement> PlacedBspInserts()
	{
		std::vector<world::BspInsertPlacement> bspInserts;
		for (const auto& [id, placed] : Current().placed)
			bspInserts.push_back(placed.placement);
		return bspInserts;
	}

	std::shared_ptr<const world::ChunkSnapshot> LoadedChunks()
	{
		auto loaded = Current().loaded.load();
		if (!loaded || loaded->world != world::CurrentWorld())
			return nullptr;
		return loaded->chunks;
	}
}
