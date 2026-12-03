#pragma once

#include "gmx/math/vector.h"
#include "gmx/partition/spatial_grid.h"
#include "gmx/world/ground.h"
#include "gmx/world/triangle_mesh.h"

#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What a world's layers make, a chunk at a time. Generators only describe content: they never call the engine, and
// the engine never knows which generator made a chunk

namespace gmx::world
{
	/// A chunk's cell, counted in chunk sizes from the world's origin
	struct ChunkKey
	{
		std::int64_t x = 0;
		std::int64_t y = 0;
		std::int64_t z = 0;

		auto operator<=>(const ChunkKey&) const = default;
	};

	struct ChunkRequest
	{
		ChunkKey key;
		partition::Bounds bounds;
		/// 0 is full detail, each step up halves it
		int detail = 0;
		std::uint64_t seed = 0;
	};

	enum class Occupancy
	{
		Empty,
		Maybe,
		/// Solid all through
		Full,
	};

	inline constexpr std::int32_t ContentsSolid = 0x1;
	inline constexpr std::int32_t ContentsWater = 0x20;

	/// Solid behind the plane: dot(point, normal) <= distance
	struct BrushSide
	{
		math::Vector3d normal;
		double distance = 0.0;
		std::string material;
		TextureAxis u;
		TextureAxis v{{0.0, -1.0, 0.0}};
	};

	/// A convex solid
	struct Brush
	{
		std::vector<BrushSide> sides;
		std::int32_t contents = ContentsSolid;
		std::string surfaceProp = "default";
		/// Water's: what its top is drawn with from below, as a water material's $bottommaterial. None without
		std::string underside;
	};

	/// A model standing as a static prop
	struct Prop
	{
		std::string model;
		math::Vector3d origin;
		/// Pitch, yaw and roll, degrees
		math::Vector3f angles;
		float scale = 1.0f;
		int skin = 0;
		/// prop_static's fademindist and fademaxdist: it fades out between them. A fadeMax of 0 never fades, a negative
		/// fadeMin is fadeMax
		float fadeMin = -1.0f;
		float fadeMax = 0.0f;
	};

	/// A stock BSP placed in the world
	struct BspInsertPlacement
	{
		/// The same in every chunk the BSP-insert overlaps
		std::string id;
		std::string map;
		math::Vector3d origin;
		/// Counter-clockwise about z, seen from above
		int quarterTurns = 0;
		/// In the world, turned
		partition::Bounds bounds;
	};

	/// A region a layer claims before any layer makes content
	struct Stamp
	{
		enum class Kind
		{
			/// Nothing from other layers in it
			Clear,
			/// Ground stops at height in it
			Flatten,
		};

		Kind kind = Kind::Clear;
		partition::Bounds region;
		double height = 0.0;
		/// The layer that made it, which it doesn't apply to
		std::size_t layer = 0;
	};

	/// What one layer made in one chunk
	struct ChunkContent
	{
		std::vector<Brush> brushes;
		/// In the world's coordinates
		TriangleMesh mesh;
		std::vector<Prop> props;
		std::vector<BspInsertPlacement> bspInserts;
	};

	/// The content of the layers a generator reads, in the chunk it's making
	class LayerReads
	{
	public:
		/// nullptr unless the layer was declared as read
		const ChunkContent* Of(std::string_view layer) const;

		void Add(std::string name, const ChunkContent* content);

	private:
		std::map<std::string, const ChunkContent*, std::less<>> layers_;
	};

	class Generator
	{
	public:
		virtual ~Generator() = default;

		virtual Occupancy OccupancyIn(const partition::Bounds& region) const = 0;

		/// From the generator's own settings only
		virtual void StampsIn(const ChunkRequest&, std::vector<Stamp>&) const {}

		/// The height of the ground it makes at a point, for layers that stand things on it. Nullopt where it makes none
		virtual std::optional<double> GroundAt(double, double) const { return std::nullopt; }

		/// The height of the mesh it makes at a detail, which can be coarser than GroundAt. GroundAt without its own
		virtual std::optional<double> SurfaceAt(double x, double y, int) const { return GroundAt(x, y); }

		/// stamps are the other layers' that touch the chunk
		virtual void Generate(const ChunkRequest& request, std::span<const Stamp> stamps, const LayerReads& reads,
			ChunkContent& content) const = 0;
	};
}
