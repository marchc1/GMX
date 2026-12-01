#include "gmx/engine/bsp_insert_shell.h"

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

	std::expected<ShellOpened, std::string> OpenShell(const ShellArrays& arrays, std::span<const std::uint32_t> skyBrushes,
		std::span<const std::uint32_t> skyboxBrushes)
	{
		if (!arrays.brushes || !arrays.leafs || !arrays.leafBrushes)
			return std::unexpected("the collision data isn't loaded");

		std::unordered_set<std::uint32_t> sky;
		for (auto brush : skyBrushes)
		{
			if (brush >= arrays.brushCount)
				continue;
			auto* record = arrays.brushes + brush * BrushSize;
			if (!(Field<std::int32_t>(record, 0) & ContentsSolid))
				return std::unexpected(std::format("sky brush {} isn't solid in the collision data", brush));
			sky.insert(brush);
		}
		for (auto brush : skyboxBrushes)
		{
			if (brush < arrays.brushCount)
				sky.insert(brush);
		}
		for (auto brush : sky)
		{
			std::int32_t empty = 0;
			std::memcpy(arrays.brushes + brush * BrushSize, &empty, sizeof(empty));
		}

		ShellOpened opened{.brushes = sky.size()};
		for (std::uint32_t i = 0; i < arrays.leafCount; ++i)
		{
			auto* leaf = arrays.leafs + i * LeafSize;
			auto first = Field<std::uint16_t>(leaf, LeafFirstBrush);
			auto count = Field<std::uint16_t>(leaf, LeafBrushCount);
			// outside the sealed map: solid with no brush in it
			bool outside = count == 0 && (Field<std::int32_t>(leaf, 0) & ContentsSolid);
			bool touched = outside;
			std::int32_t contents = 0;
			for (std::uint32_t b = 0; b < count; ++b)
			{
				auto brush = arrays.leafBrushes[first + b];
				touched = touched || sky.contains(brush);
				contents |= Field<std::int32_t>(arrays.brushes + brush * BrushSize, 0);
			}
			if (!touched)
				continue;
			std::memcpy(leaf, &contents, sizeof(contents));
			++opened.leaves;
		}
		return opened;
	}

	void OpenBspInsertShell(const world::World& world)
	{
		auto& state = Current();
		auto loads = MapLoads();
		if (state.opened == loads || !state.arrays.brushes)
			return;
		std::scoped_lock lock(state.mutex);
		if (state.opened == loads)
			return;
		state.opened = loads;

		ShellArrays arrays{
			.leafs = ReadAt<std::byte*>(state.arrays.leafs),
			.leafCount = world.leafCount,
			.leafBrushes = ReadAt<std::uint16_t*>(state.arrays.leafBrushes),
			.brushes = ReadAt<std::byte*>(state.arrays.brushes),
			.brushCount = world.brushCount,
		};
		auto opened = OpenShell(arrays, world.skyBrushes);
		if (!opened)
			return Log::Warning("map {}: {}, its sky stays solid", world.map, opened.error());
		Log::Info("map {}: opened its shell, {} sky brushes and {} leaves", world.map, opened->brushes, opened->leaves);
	}
}
