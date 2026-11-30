#pragma once

#include "gmx/engine/collision_binary.h"
#include "gmx/math/vector.h"
#include "gmx/world/chunk_table.h"
#include "gmx/world/island_catalog.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <vector>

// A stock map's collision loaded beside the main map's: its own CCollisionBSPData, filled by the engine's loader into
// GMX's memory, and traced by the engine's own walkers in the map's coordinates.
// The loader puts what it allocates on the hunk, which is only freed when the level changes, so while an island loads
// its allocations go to the island instead. Displacement collision lives in three globals: they point at an island
// only while it loads, is traced or is freed, under the displacement lock

namespace gmx::engine
{
	/// Exclusive while the displacement globals point at an island. Stock world traces hold it shared
	std::shared_mutex& DisplacementLock();

	/// The main map's world vcollide_t, as IslandCollision::WorldCollide gives an island's. Null without one
	const std::byte* MainWorldCollide();

	/// A brush as the planes of a physics hull, the way vbsp makes one: its sides but the bevels, each a normal and a
	/// distance
	struct HullBrush
	{
		int index = 0;
		std::vector<float> planes;
	};

	class IslandCollision : public std::enable_shared_from_this<IslandCollision>
	{
	public:
		~IslandCollision();
		IslandCollision(const IslandCollision&) = delete;
		IslandCollision& operator=(const IslandCollision&) = delete;

		/// file is the map on disk, for its sky brushes. Main thread, outside a map load
		static std::expected<std::shared_ptr<IslandCollision>, std::string> Load(const std::string& map,
			const std::filesystem::path& file);

		/// A Ray_t in the island's coordinates into a trace_t, the way CM_BoxTrace fills one
		void Trace(const std::byte* ray, int mask, std::byte* trace) const;

		/// What CM_PointContents gives for a point in the island's coordinates
		int Contents(const math::Vector3f& point) const;

		const std::string& Map() const { return map_; }
		/// The map on disk it was loaded from
		const std::filesystem::path& File() const { return file_; }

		/// The world model's vcollide_t (solid count, solids, key values), loaded with its collision. Null without one
		const std::byte* WorldCollide() const;

		/// The brushes in the world model's leaves with any of contents, by index, as vbsp collects them for its
		/// physics. Opened brushes have none
		std::vector<HullBrush> WorldBrushes(int contents) const;

		/// A texdata's surface data index, as the loader looked up its material's $surfaceprop. -1 past the end
		int SurfaceProp(int texdata) const;

		/// What the loader put on the island's hunk, and its CCollisionBSPData
		std::size_t Bytes() const { return bytes_; }

	private:
		IslandCollision() = default;

		friend void* IslandHunkAlloc(std::size_t size);

		struct Displacements
		{
			int count = 0;
			void* trees = nullptr;
			void* bounds = nullptr;
			int treeCount = 0;
		};

		std::string map_;
		std::filesystem::path file_;
		std::unique_ptr<std::byte[]> bsp_;
		std::vector<std::unique_ptr<std::byte[]>> memory_;
		Displacements displacements_;
		int brushCount_ = 0;
		std::size_t bytes_ = 0;
	};

	/// An island's collision placed in the world
	class IslandPiece final : public world::CollisionPiece
	{
	public:
		IslandPiece(std::shared_ptr<const IslandCollision> collision, const world::IslandPlacement& placement)
			: collision_(std::move(collision)), origin_(placement.origin), turns_(placement.quarterTurns), bounds_(placement.bounds)
		{
		}

		const partition::Bounds& Bounds() const override { return bounds_; }
		const IslandCollision& Collision() const { return *collision_; }
		const math::Vector3d& Origin() const { return origin_; }
		int QuarterTurns() const { return turns_; }

	private:
		std::shared_ptr<const IslandCollision> collision_;
		math::Vector3d origin_;
		int turns_;
		partition::Bounds bounds_;
	};

	/// Island pieces, each map's collision loaded once and shared by its placements.
	/// A map stays loaded after its last piece goes, until the maps no piece uses take more than the budget: then the
	/// least recently used go
	class IslandPieces final : public world::PieceSource
	{
	public:
		static constexpr std::size_t DefaultBudget = std::size_t{1} << 30;

		explicit IslandPieces(std::vector<std::filesystem::path> mapFolders, std::size_t budget = DefaultBudget)
			: catalog_(std::move(mapFolders)), budget_(budget)
		{
		}

		std::expected<std::shared_ptr<const world::CollisionPiece>, std::string> IslandCollision(
			const world::IslandPlacement& island) override;

	private:
		struct Loaded
		{
			std::shared_ptr<const engine::IslandCollision> collision;
			std::uint64_t used = 0;
		};

		void Trim();

		world::MapFolderCatalog catalog_;
		std::size_t budget_;
		std::uint64_t uses_ = 0;
		std::map<std::string, Loaded, std::less<>> loaded_;
	};

	/// Hooks the hunk and the displacement physics while islands load
	std::expected<void, std::string> InstallIslandCollision(const CollisionBinary& binary);

	/// While the engine's map loader is open: islands can't load then
	bool MapLoading();
}
