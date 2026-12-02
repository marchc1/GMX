#pragma once

#include "gmx/engine/collision_binary.h"
#include "gmx/math/vector.h"
#include "gmx/world/chunk_table.h"
#include "gmx/world/bsp_insert_catalog.h"
#include "gmx/world/mesh_trace.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <vector>

// A stock map's collision loaded beside the main map's: its own CCollisionBSPData, filled by the engine's loader into
// GMX's memory, and traced by the engine's own walkers in the map's coordinates. A map's registered mesh is traced
// beside it, the nearer hit winning.
// The loader puts what it allocates on the hunk, which is only freed when the level changes, so while a BSP-insert loads
// its allocations go to the BSP-insert instead. Displacement collision lives in three globals: they point at a BSP-insert
// only while it loads, is traced or is freed, under the displacement lock

namespace gmx::engine
{
	/// Exclusive while the displacement globals point at a BSP-insert. Stock world traces hold it shared
	std::shared_mutex& DisplacementLock();

	/// The main map's world vcollide_t, as BspInsertCollision::WorldCollide gives a BSP-insert's. Null without one
	const std::byte* MainWorldCollide();

	/// A brush as the planes of a physics hull, the way vbsp makes one: its sides but the bevels, each a normal and a
	/// distance
	struct HullBrush
	{
		int index = 0;
		std::vector<float> planes;
	};

	class BspInsertCollision : public std::enable_shared_from_this<BspInsertCollision>
	{
	public:
		~BspInsertCollision();
		BspInsertCollision(const BspInsertCollision&) = delete;
		BspInsertCollision& operator=(const BspInsertCollision&) = delete;

		/// file is the map on disk, for its sky brushes. Main thread, outside a map load
		static std::expected<std::shared_ptr<BspInsertCollision>, std::string> Load(const std::string& map,
			const std::filesystem::path& file);

		/// A Ray_t in the BSP-insert's coordinates into a trace_t, the way CM_BoxTrace fills one
		void Trace(const std::byte* ray, int mask, std::byte* trace) const;

		/// What CM_PointContents gives for a point in the BSP-insert's coordinates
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

		/// Null without one
		const world::TriangleMesh* Mesh() const { return meshTree_ ? &meshTree_->Mesh() : nullptr; }
		/// A mesh material's surface data index, -1 when the map has no texinfo for it
		int MeshSurfaceProp(std::uint32_t material) const;

		/// What the loader put on the BSP-insert's hunk, and its CCollisionBSPData
		std::size_t Bytes() const { return bytes_; }

	private:
		BspInsertCollision() = default;

		friend void* BspInsertHunkAlloc(std::size_t size);

		/// The mesh's hit into a trace Trace filled, where it's nearer
		void TraceMesh(const std::array<float, 3>& start, const std::array<float, 3>& delta, const std::array<float, 3>& extents,
			std::byte* trace) const;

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
		std::unique_ptr<world::MeshTraceTree> meshTree_;
		/// By mesh material, its texinfo's surface, -1 without one
		std::vector<int> meshSurfaces_;
		int brushCount_ = 0;
		std::size_t bytes_ = 0;
	};

	/// A BSP-insert's collision placed in the world
	class BspInsertPiece final : public world::CollisionPiece
	{
	public:
		BspInsertPiece(std::shared_ptr<const BspInsertCollision> collision, const world::BspInsertPlacement& placement)
			: collision_(std::move(collision)), origin_(placement.origin), turns_(placement.quarterTurns), bounds_(placement.bounds)
		{
		}

		const partition::Bounds& Bounds() const override { return bounds_; }
		const BspInsertCollision& Collision() const { return *collision_; }
		const math::Vector3d& Origin() const { return origin_; }
		int QuarterTurns() const { return turns_; }

	private:
		std::shared_ptr<const BspInsertCollision> collision_;
		math::Vector3d origin_;
		int turns_;
		partition::Bounds bounds_;
	};

	/// BSP-insert pieces, each map's collision loaded once and shared by its placements.
	/// A map stays loaded after its last piece goes, until the maps no piece uses take more than the budget: then the
	/// least recently used go
	class BspInsertPieces final : public world::PieceSource
	{
	public:
		static constexpr std::size_t DefaultBudget = std::size_t{1} << 30;

		explicit BspInsertPieces(std::vector<std::filesystem::path> mapFolders, std::size_t budget = DefaultBudget)
			: catalog_(std::move(mapFolders)), budget_(budget)
		{
		}

		std::expected<std::shared_ptr<const world::CollisionPiece>, std::string> BspInsertCollision(
			const world::BspInsertPlacement& bspInsert) override;

		/// Compiled into the cache's chunks folder as gmx_chunk_<hash>, written once. The hash is of its content, and its
		/// origin when it has a mesh or props: a mesh is lit among its neighbours, a map of its own. Its mesh and props are
		/// registered with it, and let go with its collision
		std::expected<world::GeneratedMap, std::string> Generated(const world::ChunkContent& content, const math::Vector3d& origin,
			const world::SkyLight* sky) override;

	private:
		struct Loaded
		{
			std::shared_ptr<const engine::BspInsertCollision> collision;
			std::uint64_t used = 0;
		};

		void Trim();

		world::MapFolderCatalog catalog_;
		std::size_t budget_;
		std::uint64_t uses_ = 0;
		std::map<std::string, Loaded, std::less<>> loaded_;
		/// Maps made by Generated
		std::set<std::string, std::less<>> generated_;
	};

	/// Hooks the hunk and the displacement physics while BSP-inserts load
	std::expected<void, std::string> InstallBspInsertCollision(const CollisionBinary& binary);

	/// While the engine's map loader is open: BSP-inserts can't load then
	bool MapLoading();
}
