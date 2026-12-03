#pragma once

#include "gmx/world/chunks.h"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <utility>
#include <vector>

// The world past the loaded chunks, as cells of chunks: a cell of detail d is 2^d chunks across and generated at that
// detail. The coarsest cells cover the far range around the viewer, and each one nearer the viewer than FarSplit of its
// size splits into eight of the next detail, down to FarFinest. So each detail adds a ring of about the same number of
// cells, however far the range. Cells are made on worker threads, coarsest and nearest first. Until a wanted cell is
// made, the made cells it overlaps (its parent or children) stand in for it

namespace gmx::world
{
	struct FarKey
	{
		int detail = 0;
		ChunkKey key;

		auto operator<=>(const FarKey&) const = default;
	};

	inline constexpr int FarFinest = 1;
	inline constexpr double FarSplit = 1.5;

	/// The detail of the cells far cells split from, for a range of reach
	int FarCoarsest(double chunkSize, double reach);

	/// Coarsest first, then nearest the viewer first
	std::vector<FarKey> WantedFarCells(const World& world, const math::Vector3d& viewer, double reach);

	/// Whether one is inside the other, or they're the same
	bool Overlap(const FarKey& a, const FarKey& b);

	/// The wanted cells that are made, and for each that isn't, the made ones overlapping it
	std::vector<FarKey> FarCellsToDraw(std::span<const FarKey> wanted, std::span<const FarKey> made);

	/// Generates far cells on worker threads
	class FarCellMaker
	{
	public:
		/// onWorker runs first on each thread
		FarCellMaker(std::shared_ptr<const World> world, int threads, std::function<void()> onWorker = {});
		~FarCellMaker();

		FarCellMaker(const FarCellMaker&) = delete;
		FarCellMaker& operator=(const FarCellMaker&) = delete;

		/// Replaces what's waiting, made in this order. Cells being made now still finish
		void Want(std::vector<FarKey> keys);

		/// What's been made since the last call
		std::vector<std::pair<FarKey, GeneratedChunk>> Take();

	private:
		void Work();

		std::shared_ptr<const World> world_;
		std::mutex mutex_;
		std::condition_variable wake_;
		bool stop_ = false;
		std::vector<FarKey> waiting_;
		std::size_t next_ = 0;
		std::vector<std::pair<FarKey, GeneratedChunk>> made_;
		std::function<void()> onWorker_;
		std::vector<std::jthread> threads_;
	};
}
