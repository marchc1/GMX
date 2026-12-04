#include "gmx/engine/collision_binary.h"

#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"

#include <format>
#include <tuple>

namespace gmx::engine
{
	namespace
	{
		// Addresses are in 2026.09.17

		// CM_LoadMap: PreLoad(&g_BSPData); if (name && *name) { CMapLoadHelper::Init(0, name);
		// CollisionBSPData_Load(name, &g_BSPData); CMapLoadHelper::Shutdown(); CM_DispTreeLeafnum(&g_BSPData); (0x180188284)
		constexpr const char* LoadMapPattern = "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 85 DB 74 ?? 80 3B 00 74 ?? 48 8B D3 33 C9 E8 ?? ?? ?? ?? "
											   "48 8D 15 ?? ?? ?? ?? 48 8B CB E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8D 0D ?? ?? ?? ?? E8";
		constexpr std::size_t LoadMapData = 3;
		constexpr std::size_t LoadMapPreLoad = 7;
		constexpr std::size_t LoadMapInit = 27;
		constexpr std::size_t LoadMapLoad = 42;
		constexpr std::size_t LoadMapShutdown = 47;
		constexpr std::size_t LoadMapDispTrees = 59;
		// ...then the portal-open reset and FloodAreaConnections(&g_BSPData) (0x1801882ec)
		constexpr const char* FloodPattern = "48 8D 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? EB 04 33 C0 89 07";
		constexpr std::size_t FloodCall = 7;
		constexpr const char* PreLoadPattern = "33 D2 C7 81 A8 00 00 00 01 00 00 00";
		// --s_nMapLoadRecursion, which tears down at 0
		constexpr const char* ShutdownPattern = "48 83 EC 38 8B 05 ?? ?? ?? ?? FF C8";
		constexpr std::size_t ShutdownCount = 6;

		// CollisionBSPData_Destroy: VCollideUnload on each model's vcollide (0x18018aae0)...
		constexpr const char* UnloadPattern = "48 8B 0D ?? ?? ?? ?? 48 8B 83 D8 00 00 00 48 83 C0 28 48 63 D7 48 C1 E2 06 4C 8B 01 48 03 D0 41 FF 90";
		constexpr std::size_t UnloadPhysics = 3;
		constexpr std::size_t UnloadSlot = 34;
		// ...then DispCollTrees_FreeLeafList, CM_DestroyDispPhysCollide, DispCollTrees_Free(g_pDispCollTrees) and the three
		// displacement globals cleared (0x18018ab10)
		constexpr const char* FreeDispPattern = "48 8B CB E8 ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 8B 0D ?? ?? ?? ?? E8 ?? ?? ?? ?? 48 89 35 ?? ?? ?? ?? "
												"48 89 35 ?? ?? ?? ?? 89 35";
		constexpr std::size_t FreeDispTrees = 16;
		constexpr std::size_t FreeDispCall = 20;
		constexpr std::size_t FreeDispBounds = 35;
		constexpr std::size_t FreeDispCount = 41;
		// DispCollTrees_Free: for each of g_nTrees (0x18019abf0)
		constexpr const char* FreeTreesPattern = "48 89 5C 24 08 57 48 83 EC 20 33 DB 48 8B F9 39 1D";
		constexpr std::size_t FreeTreesCount = 17;

		// a negative size is an Error, then the hunk's memory stack
		constexpr const char* HunkAllocPattern =
			"40 55 48 83 EC 20 0F B6 EA 85 C9 79 ?? 8B D1 48 8D 0D ?? ?? ?? ?? FF 15 ?? ?? ?? ?? CC 8B 05";
		constexpr const char* HunkAllocNamePattern =
			"40 55 48 83 EC 20 41 0F B6 E8 85 C9 79 ?? 8B D1 48 8D 0D ?? ?? ?? ?? FF 15 ?? ?? ?? ?? CC 8B 05";
		constexpr const char* CreateDispPhysicsPattern = "48 89 5C 24 10 48 89 6C 24 18 56 57 41 56 48 83 EC 40 33 ED";

		// In CM_BoxTrace: unswept, then point or box walks (0x180187644)
		constexpr const char* WalkPattern = "80 7F 41 00 75 10 44 8B CD 44 8B C6 48 8B D7 E8 ?? ?? ?? ?? EB 24 80 B9 2C 01 00 00 00 "
											"0F 57 D2 48 89 54 24 28 8B D6 48 89 4C 24 20 74 07 E8 ?? ?? ?? ?? EB 05 E8";
		constexpr std::size_t WalkUnswept = 15;
		constexpr std::size_t WalkRay = 46;
		constexpr std::size_t WalkBox = 53;
		// trace.surface = the empty surface, then info->m_pBSPData = &g_BSPData (0x1801874fb)
		constexpr const char* EmptySurfacePattern = "0F 10 05 ?? ?? ?? ?? 0F 11 43 40 48 89 81 30 01 00 00";
		constexpr std::size_t EmptySurfaceDisplacement = 3;
		// In CM_PointContents: leaf = CM_PointLeafnum_r(&g_BSPData, point, head) (0x18018835e)
		constexpr const char* PointLeafPattern = "4C 89 74 24 38 48 8B D5 4C 89 7C 24 30 E8";
		constexpr std::size_t PointLeafCall = 13;

		// CM_BoxTrace starts with BeginTrace...
		constexpr std::size_t BeginTraceCall = 38;
		// ...which frees a pooled TraceInfo_t: g_pMemAlloc->Free(block) (0x18018701d)
		constexpr const char* MemFreePattern = "48 8B 05 ?? ?? ?? ?? 48 8B 5A 08 48 83 E2 F8 48 8B 08 48 8B 52 F8 48 8B 01 FF 50";
		constexpr std::size_t MemFreeImport = 3;
		constexpr std::size_t MemFreeSlot = 27;

		/// Within the first bytes of a function
		constexpr std::size_t FunctionReach = 0x400;

		std::expected<std::size_t, std::string> Find(std::span<const std::byte> code, const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(signature.error());
			auto found = signature->FindUnique(code);
			if (!found)
				return std::unexpected(std::format("{}: {}", what, found.error()));
			return *found;
		}

		std::span<const std::byte> FunctionBytes(std::uintptr_t function)
		{
			return {reinterpret_cast<const std::byte*>(function), FunctionReach};
		}

		bool StartsWith(std::uintptr_t function, const char* pattern)
		{
			auto signature = Signature::Parse(pattern);
			return signature && signature->MatchesStartOf(FunctionBytes(function));
		}

		std::expected<std::uintptr_t, std::string> Call(std::uintptr_t at, const char* what)
		{
			auto target = CallTarget(at);
			if (!target)
				return std::unexpected(std::format("{}: {}", what, target.error()));
			return *target;
		}
	}

	std::expected<CollisionBinary, std::string> CollisionBinary::Locate(const ModuleImage& image, std::uintptr_t boxTrace,
		std::uintptr_t pointContents)
	{
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
		CollisionBinary binary;

		auto loadMap = Find(image.code, LoadMapPattern, "CM_LoadMap");
		if (!loadMap)
			return std::unexpected(loadMap.error());
		auto at = code + *loadMap;
		binary.bspData = RelativeTarget(at + LoadMapData);
		for (auto [offset, field, what] : {std::tuple{LoadMapPreLoad, &binary.preLoad, "CollisionBSPData_PreLoad"},
				 std::tuple{LoadMapInit, &binary.helperInit, "CMapLoadHelper::Init"},
				 std::tuple{LoadMapLoad, &binary.load, "CollisionBSPData_Load"},
				 std::tuple{LoadMapShutdown, &binary.helperShutdown, "CMapLoadHelper::Shutdown"},
				 std::tuple{LoadMapDispTrees, &binary.dispTreeLeafnum, "CM_DispTreeLeafnum"}})
		{
			auto target = Call(at + offset, what);
			if (!target)
				return std::unexpected(target.error());
			*field = *target;
		}
		if (!StartsWith(binary.preLoad, PreLoadPattern))
			return std::unexpected("CollisionBSPData_PreLoad doesn't look as expected");
		if (!StartsWith(binary.helperShutdown, ShutdownPattern))
			return std::unexpected("CMapLoadHelper::Shutdown doesn't look as expected");
		binary.helperOpen = RelativeTarget(binary.helperShutdown + ShutdownCount);
		auto flood = Find({reinterpret_cast<const std::byte*>(at), 0x80}, FloodPattern, "FloodAreaConnections");
		if (!flood)
			return std::unexpected(flood.error());
		auto floodCall = Call(at + *flood + FloodCall, "FloodAreaConnections");
		if (!floodCall)
			return std::unexpected(floodCall.error());
		binary.floodAreas = *floodCall;

		auto unload = Find(image.code, UnloadPattern, "CollisionBSPData_Destroy's VCollideUnload");
		if (!unload)
			return std::unexpected(unload.error());
		binary.physCollision = RelativeTarget(code + *unload + UnloadPhysics);
		binary.collideUnloadSlot = ReadAt<std::int32_t>(code + *unload + UnloadSlot) / 8;
		auto freeDisp = Find(image.code, FreeDispPattern, "CollisionBSPData_Destroy's displacements");
		if (!freeDisp)
			return std::unexpected(freeDisp.error());
		at = code + *freeDisp;
		binary.dispTrees = RelativeTarget(at + FreeDispTrees);
		binary.dispBounds = RelativeTarget(at + FreeDispBounds);
		binary.dispCount = RelativeTarget(at + FreeDispCount);
		auto freeTrees = Call(at + FreeDispCall, "DispCollTrees_Free");
		if (!freeTrees)
			return std::unexpected(freeTrees.error());
		binary.freeDispTrees = *freeTrees;
		if (!StartsWith(binary.freeDispTrees, FreeTreesPattern))
			return std::unexpected("DispCollTrees_Free doesn't look as expected");
		binary.dispTreeCount = RelativeTarget(binary.freeDispTrees + FreeTreesCount);

		for (auto [pattern, field, what] : {std::tuple{HunkAllocPattern, &binary.hunkAlloc, "Hunk_Alloc"},
				 std::tuple{HunkAllocNamePattern, &binary.hunkAllocName, "Hunk_AllocName"},
				 std::tuple{CreateDispPhysicsPattern, &binary.createDispPhysics, "CM_CreateDispPhysCollide"}})
		{
			auto found = Find(image.code, pattern, what);
			if (!found)
				return std::unexpected(found.error());
			*field = code + *found;
		}

		auto walk = Find(FunctionBytes(boxTrace), WalkPattern, "CM_BoxTrace's walks");
		if (!walk)
			return std::unexpected(walk.error());
		for (auto [offset, field, what] : {std::tuple{WalkUnswept, &binary.unsweptTrace, "CM_UnsweptBoxTrace"},
				 std::tuple{WalkRay, &binary.rayWalk, "CM_RecursiveHullCheckImpl<true>"},
				 std::tuple{WalkBox, &binary.boxWalk, "CM_RecursiveHullCheckImpl<false>"}})
		{
			auto target = Call(boxTrace + *walk + offset, what);
			if (!target)
				return std::unexpected(target.error());
			*field = *target;
		}
		auto empty = Find(FunctionBytes(boxTrace), EmptySurfacePattern, "CM_BoxTrace's empty surface");
		if (!empty)
			return std::unexpected(empty.error());
		binary.emptySurface = RelativeTarget(boxTrace + *empty + EmptySurfaceDisplacement);

		auto leaf = Find(FunctionBytes(pointContents), PointLeafPattern, "CM_PointContents' leaf");
		if (!leaf)
			return std::unexpected(leaf.error());
		auto pointLeaf = Call(pointContents + *leaf + PointLeafCall, "CM_PointLeafnum_r");
		if (!pointLeaf)
			return std::unexpected(pointLeaf.error());
		binary.pointLeaf = *pointLeaf;

		auto beginTrace = Call(boxTrace + BeginTraceCall, "BeginTrace");
		if (!beginTrace)
			return std::unexpected(beginTrace.error());
		auto free = Find(FunctionBytes(*beginTrace), MemFreePattern, "BeginTrace's g_pMemAlloc->Free");
		if (!free)
			return std::unexpected(free.error());
		binary.memAllocImport = RelativeTarget(*beginTrace + *free + MemFreeImport);
		binary.memFreeSlot = ReadAt<std::uint8_t>(*beginTrace + *free + MemFreeSlot) / 8;
		return binary;
	}
}
