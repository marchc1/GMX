#pragma once

#include "gmx/world/chunks.h"
#include "gmx/world/sky_light.h"

#include <atomic>
#include <expected>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <vector>

// The chunks loaded around the viewers, and what they collide with. Chunks hold pieces: compiled data at a double
// origin, which chunks can share. A BSP-insert is one piece in every chunk it overlaps, loaded with the first of them and
// dropped with the last. What layers generate in a chunk is compiled into a BSP-insert of its own. The engine side makes
// the pieces; nothing here knows what's in them

namespace gmx::world
{
	enum class LoadLevel : std::uint8_t
	{
		None,
		/// Collision pieces only
		Collision,
		/// Collision, map entities and render data
		Full,
	};

	class CollisionPiece
	{
	public:
		virtual ~CollisionPiece() = default;

		/// In the world
		virtual const partition::Bounds& Bounds() const = 0;
	};

	struct GeneratedMap
	{
		std::string map;
		/// What's in it, in its coordinates
		partition::Bounds bounds;
	};

	/// Makes pieces from what layers placed
	class PieceSource
	{
	public:
		virtual ~PieceSource() = default;

		virtual std::expected<std::shared_ptr<const CollisionPiece>, std::string> BspInsertCollision(const BspInsertPlacement& bspInsert) = 0;

		/// Generated brushes and mesh compiled into a map BSP-inserts can be made of, in coordinates from origin
		virtual std::expected<GeneratedMap, std::string> Generated(const ChunkContent& content, const math::Vector3d& origin,
			const SkyLight* sky) = 0;
	};

	struct LoadedChunk
	{
		ChunkKey key;
		LoadLevel level = LoadLevel::None;
		std::vector<std::shared_ptr<const CollisionPiece>> collision;
		/// What layers generated in it, one of its BSP-inserts. Null without any
		std::shared_ptr<const CollisionPiece> generated;
	};

	/// What's loaded at one moment. Never changes once made, so traces on any thread can hold one
	struct ChunkSnapshot
	{
		std::map<ChunkKey, std::shared_ptr<const LoadedChunk>> chunks;
		/// Each piece once, however many chunks hold it
		std::vector<std::shared_ptr<const CollisionPiece>> pieces;

		template <class Visit>
		void ForEachPieceTouching(const partition::Bounds& box, Visit&& visit) const
		{
			for (const auto& piece : pieces)
			{
				if (partition::Overlaps(piece->Bounds(), box))
					visit(*piece);
			}
		}
	};

	class ChunkTable
	{
	public:
		ChunkTable(std::shared_ptr<const World> world, PieceSource& source);

		/// Loads every chunk within range of a viewer, or within colliderRange of a collider, and drops the ones further
		/// than that plus margin from all of them. Chunks no layer has anything in aren't kept. Looks again only once one
		/// has moved an eighth of a chunk, loading that much further. Main thread only
		void Update(std::span<const math::Vector3d> viewers, double range, double margin, std::span<const math::Vector3d> colliders = {},
			double colliderRange = 0.0);

		std::shared_ptr<const ChunkSnapshot> Snapshot() const { return snapshot_.load(); }
		const World& GetWorld() const { return *world_; }
		/// BSP-inserts that failed to load, by id, and why. Not tried again
		const std::map<std::string, std::string, std::less<>>& Failures() const { return failed_; }

	private:
		std::shared_ptr<const LoadedChunk> Load(const ChunkKey& key);

		std::shared_ptr<const World> world_;
		PieceSource& source_;
		std::map<ChunkKey, std::shared_ptr<const LoadedChunk>> loaded_;
		std::map<std::string, std::weak_ptr<const CollisionPiece>, std::less<>> bspInserts_;
		std::map<std::string, std::string, std::less<>> failed_;
		/// Where the viewers and colliders were when last looked around, and at what distances
		std::vector<std::pair<math::Vector3d, double>> lookedFrom_;
		double lookedMargin_ = 0.0;
		std::atomic<std::shared_ptr<const ChunkSnapshot>> snapshot_;
	};

	/// The shortest distance from point to box, 0 inside
	double DistanceTo(const partition::Bounds& box, const math::Vector3d& point);
}
