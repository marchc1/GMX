#pragma once

#include "gmx/math/vector.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

// The engine's spatial partition, without its world bounds and in double.
// Same rules as the stock one: elements belong to lists, live in the client tree, the server tree or both,
// and a query sees elements of its tree that share a list with it and overlap it, padded by 1/32.
// Cells are hashed, so space is unbounded; huge elements and huge queries fall back to walking what's there

namespace gmx::partition
{
	using Handle = std::uint16_t;
	using ListMask = std::uint32_t;

	inline constexpr Handle InvalidHandle = 0xFFFF;

	/// SPHASH_EPS, added around every element
	inline constexpr double Padding = 0.03125;

	struct Bounds
	{
		math::Vector3d min;
		math::Vector3d max;
	};

	/// A box moving from start to start + delta. Zero extents is a ray
	struct Sweep
	{
		math::Vector3d start;
		math::Vector3d delta;
		math::Vector3d extents;
	};

	struct Match
	{
		Handle handle = InvalidHandle;
		std::uint32_t generation = 0;
		void* entity = nullptr;
	};

	bool Overlaps(const Bounds& a, const Bounds& b);
	bool Contains(const Bounds& box, const math::Vector3d& point);
	/// From a point to the nearest point of a box, 0 inside it
	double DistanceTo(const Bounds& box, const math::Vector3d& point);
	/// Whether the sweep touches box at any point of its path, edges included
	bool Touches(const Sweep& sweep, const Bounds& box);

	class SpatialGrid
	{
	public:
		/// clientLists: the lists that make a query or an element use the client tree
		explicit SpatialGrid(ListMask clientLists);

		void Clear();

		/// InvalidHandle when all 65535 are taken
		Handle Create(void* entity);
		void Destroy(Handle handle);

		void AddLists(Handle handle, ListMask lists);
		void RemoveLists(Handle handle, ListMask lists);
		void SetLists(Handle handle, ListMask lists);

		/// ElementMoved: puts it in the trees its lists use, at these bounds
		void Move(Handle handle, const Bounds& bounds);
		/// InsertIntoTree: like Move, but only for trees it isn't in yet
		void Place(Handle handle, const Bounds& bounds);

		void SetHidden(Handle handle, bool hidden);

		/// What the handle was made for, or null for a dead one
		void* EntityOf(Handle handle) const;

		/// Whether a match is still the same, unhidden element
		bool StillValid(const Match& match) const;
		/// Where a live element is, padded
		bool BoundsOf(Handle handle, Bounds& out) const;

		void QueryBox(ListMask lists, const Bounds& box, std::vector<Match>& out) const;
		void QueryPoint(ListMask lists, const math::Vector3d& point, std::vector<Match>& out) const;
		void QuerySweep(ListMask lists, const Sweep& sweep, std::vector<Match>& out) const;

		std::size_t Count() const;

	private:
		enum TreeFlag : std::uint8_t
		{
			InClientTree = 1 << 0,
			InServerTree = 1 << 1,
		};

		static constexpr int Levels = 4;
		/// 256, 1024, 4096, 16384 like the stock voxel tree
		static constexpr std::array<double, Levels> CellSizes = {256.0, 1024.0, 4096.0, 16384.0};
		/// Elements wider than this many top level cells go in a plain list
		static constexpr std::int64_t MaxTopLevelSpan = 4;

		struct Cell
		{
			std::int64_t x = 0;
			std::int64_t y = 0;
			std::int64_t z = 0;

			bool operator==(const Cell&) const = default;
		};

		struct CellHash
		{
			std::size_t operator()(const Cell& cell) const;
		};

		struct CellRange
		{
			Cell min;
			Cell max;

			std::uint64_t Count() const;
		};

		static constexpr int Oversized = -1;
		static constexpr int Nowhere = -2;

		struct Element
		{
			void* entity = nullptr;
			std::uint32_t generation = 0;
			ListMask lists = 0;
			std::uint8_t trees = 0;
			bool hidden = false;
			bool alive = false;
			int level = Nowhere;
			Bounds bounds;
		};

		using CellMap = std::unordered_map<Cell, std::vector<Handle>, CellHash>;

		std::uint8_t TreesFor(ListMask lists) const;
		std::uint8_t TreeOfQuery(ListMask lists) const;

		static int LevelFor(const Bounds& bounds);
		static CellRange RangeAt(int level, const Bounds& bounds);

		void Link(Handle handle);
		void Unlink(Handle handle);
		void SetBounds(Handle handle, const Bounds& padded, std::uint8_t trees);

		/// sweep is set for sweeps, which can walk their path instead of their whole reach
		template <class Test>
		void Collect(ListMask lists, const Bounds& reach, const Test& test, const Sweep* sweep, std::vector<Match>& out) const;

		bool Matches(const Element& element, ListMask lists, std::uint8_t tree) const;
		void Publish(Handle handle);

		// generation << 32 | flags, readable without the lock while enumerators run
		static constexpr std::uint64_t ValidAlive = 1;
		static constexpr std::uint64_t ValidHidden = 2;

		ListMask clientLists_;
		std::vector<Element> elements_;
		std::vector<Handle> free_;
		std::array<CellMap, Levels> cells_;
		std::vector<Handle> oversized_;
		std::size_t count_ = 0;
		std::unique_ptr<std::atomic<std::uint64_t>[]> validity_;
		mutable std::shared_mutex mutex_;
	};
}
