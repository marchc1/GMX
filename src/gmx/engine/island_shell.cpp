#include "gmx/engine/island_shell.h"

#include "gmx/engine/map_bounds.h"
#include "gmx/log.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"

#include <atomic>
#include <cstring>
#include <format>
#include <mutex>
#include <unordered_set>

namespace gmx::engine
{
	namespace
	{
		// in CM_PointContents: leaf = &map_leafs[CM_PointLeafnum(...)], then its brushes through map_leafbrushes
		constexpr const char* LeafsPattern = "4C 03 35 ?? ?? ?? ?? 45 8B 3E 66 45 3B 66 0A";
		constexpr std::size_t LeafsDisplacement = 3;
		constexpr const char* BrushesPattern =
			"41 0F B7 46 08 48 8B 3D ?? ?? ?? ?? 03 C6 48 63 C8 48 8B 05 ?? ?? ?? ?? 0F B7 0C 48";
		constexpr std::size_t BrushesDisplacement = 8;
		constexpr std::size_t LeafBrushesDisplacement = 20;

		constexpr std::size_t LeafSize = 16;
		constexpr std::size_t LeafFirstBrush = 8;
		constexpr std::size_t LeafBrushCount = 10;
		constexpr std::size_t BrushSize = 12;
		constexpr std::int32_t ContentsSolid = 1;

		struct State
		{
			CollisionArrays arrays;
			std::mutex mutex;
			std::uint64_t opened = 0;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		std::expected<std::uintptr_t, std::string> Find(std::uintptr_t function, const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(signature.error());
			auto at = signature->FindUnique({reinterpret_cast<const std::byte*>(function), 0x120});
			if (!at)
				return std::unexpected(std::format("CM_PointContents' {}: {}", what, at.error()));
			return function + *at;
		}

		template <class T>
		T Field(std::byte* record, std::size_t offset)
		{
			T value;
			std::memcpy(&value, record + offset, sizeof(T));
			return value;
		}
	}

	std::expected<CollisionArrays, std::string> CollisionArrays::Locate(std::uintptr_t pointContents)
	{
		auto leafs = Find(pointContents, LeafsPattern, "leaves");
		if (!leafs)
			return std::unexpected(leafs.error());
		auto brushes = Find(pointContents, BrushesPattern, "brushes");
		if (!brushes)
			return std::unexpected(brushes.error());
		return CollisionArrays{
			.leafs = RelativeTarget(*leafs + LeafsDisplacement),
			.leafBrushes = RelativeTarget(*brushes + LeafBrushesDisplacement),
			.brushes = RelativeTarget(*brushes + BrushesDisplacement),
		};
	}

	void SetCollisionArrays(const CollisionArrays& arrays)
	{
		Current().arrays = arrays;
	}

	void OpenIslandShell(const world::World& world)
	{
		auto& state = Current();
		auto loads = MapLoads();
		if (state.opened == loads || !state.arrays.brushes)
			return;
		std::scoped_lock lock(state.mutex);
		if (state.opened == loads)
			return;
		state.opened = loads;

		auto* brushes = ReadAt<std::byte*>(state.arrays.brushes);
		auto* leafs = ReadAt<std::byte*>(state.arrays.leafs);
		auto* leafBrushes = ReadAt<std::uint16_t*>(state.arrays.leafBrushes);
		if (!brushes || !leafs || !leafBrushes)
			return Log::Warning("map {}: the collision data isn't loaded, its sky stays solid", world.map);

		std::unordered_set<std::uint32_t> sky;
		for (auto brush : world.skyBrushes)
		{
			if (brush >= world.brushCount)
				continue;
			auto* record = brushes + brush * BrushSize;
			if (!(Field<std::int32_t>(record, 0) & ContentsSolid))
				return Log::Warning("map {}: sky brush {} isn't solid in the collision data, its sky stays solid", world.map, brush);
			sky.insert(brush);
		}
		for (auto brush : sky)
		{
			std::int32_t empty = 0;
			std::memcpy(brushes + brush * BrushSize, &empty, sizeof(empty));
		}

		int changedLeaves = 0;
		for (std::uint32_t i = 0; i < world.leafCount; ++i)
		{
			auto* leaf = leafs + i * LeafSize;
			auto first = Field<std::uint16_t>(leaf, LeafFirstBrush);
			auto count = Field<std::uint16_t>(leaf, LeafBrushCount);
			bool touched = false;
			std::int32_t contents = 0;
			for (std::uint32_t b = 0; b < count; ++b)
			{
				auto brush = leafBrushes[first + b];
				touched = touched || sky.contains(brush);
				contents |= Field<std::int32_t>(brushes + brush * BrushSize, 0);
			}
			if (!touched)
				continue;
			std::memcpy(leaf, &contents, sizeof(contents));
			++changedLeaves;
		}
		Log::Info("map {}: opened its shell, {} sky brushes and {} leaves", world.map, sky.size(), changedLeaves);
	}
}
