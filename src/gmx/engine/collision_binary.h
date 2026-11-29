#pragma once

#include "gmx/platform/module.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>

// Where engine.dll keeps its collision BSP code and data, for loading and tracing more than one map (2026.09.17).
// The engine has one CCollisionBSPData, g_BSPData, but its loader and its trace walkers take the BSP as a parameter;
// only the entry points pick g_BSPData. Displacements are the exception: their collision trees are three globals

namespace gmx::engine
{
	// CCollisionBSPData, 0x2c0 bytes
	namespace bsp
	{
		inline constexpr std::size_t Size = 0x2c0;
		inline constexpr std::ptrdiff_t BrushSides = 0x70;
		inline constexpr std::ptrdiff_t BoxBrushes = 0x80;
		inline constexpr std::ptrdiff_t Planes = 0x90;
		inline constexpr std::ptrdiff_t NodeCount = 0x98;
		inline constexpr std::ptrdiff_t Nodes = 0xa0;
		inline constexpr std::ptrdiff_t LeafCount = 0xa8;
		inline constexpr std::ptrdiff_t Leafs = 0xb0;
		inline constexpr std::ptrdiff_t LeafBrushes = 0xc8;
		inline constexpr std::ptrdiff_t ModelCount = 0xd0;
		inline constexpr std::ptrdiff_t Models = 0xd8;
		inline constexpr std::ptrdiff_t BrushCount = 0xe0;
		inline constexpr std::ptrdiff_t Brushes = 0xe8;
		/// CDiscardableArray<char>: count, then a CUtlBuffer (memory, allocation count, grow size, get, put, error, flags,
		/// tab, max put, offset, its get and put overflow functions, byte swapper), then the file name it reads from
		inline constexpr std::ptrdiff_t EntityMemory = 0x120;
		inline constexpr std::ptrdiff_t EntityError = 0x138;
		inline constexpr std::ptrdiff_t EntityFlags = 0x139;
		inline constexpr std::ptrdiff_t EntityTab = 0x13c;
		inline constexpr std::ptrdiff_t EntityOverflow = 0x148;
		inline constexpr std::ptrdiff_t EntityFile = 0x160;
		inline constexpr std::ptrdiff_t AreaPortalCount = 0x278;
		/// map_surfaces, a csurface_t per texdata (CollisionBSPData_Load indexes it so at 0x18018ae6b), and how many
		inline constexpr std::ptrdiff_t SurfaceCount = 0x298;
		inline constexpr std::ptrdiff_t Surfaces = 0x2a8;
		inline constexpr std::ptrdiff_t PortalOpenCount = 0x2b4;
		inline constexpr std::ptrdiff_t PortalOpen = 0x2b8;

		/// cleaf_t: contents, cluster, area and flags, first leaf brush, leaf brush count, displacements
		inline constexpr std::size_t LeafSize = 16;
		inline constexpr std::ptrdiff_t LeafFirstBrush = 8;
		inline constexpr std::ptrdiff_t LeafBrushCount = 10;
		/// cbrush_t: contents, side count (-1 for a box brush), first side or box brush
		inline constexpr std::size_t BrushSize = 12;
		/// cnode_t: plane, children (negative for a leaf)
		inline constexpr std::size_t NodeSize = 16;
		inline constexpr std::ptrdiff_t NodeChildren = 8;
		/// csurface_t: name, surface data index, flags
		inline constexpr std::size_t SurfaceSize = 16;
		inline constexpr std::ptrdiff_t SurfaceProps = 8;
		/// cbrushside_t: plane, surface, whether it's a bevel
		inline constexpr std::size_t BrushSideSize = 16;
		inline constexpr std::ptrdiff_t BrushSideBevel = 0xa;
		/// cboxbrush_t: mins, then maxs 16 bytes in
		inline constexpr std::size_t BoxBrushSize = 48;
		/// cmodel_t: mins, maxs, origin, head node, vcollide
		inline constexpr std::size_t ModelSize = 0x40;
		inline constexpr std::ptrdiff_t ModelHeadNode = 0x24;
		inline constexpr std::ptrdiff_t ModelCollide = 0x28;
	}

	// TraceInfo_t, 0x1d8 bytes
	namespace traceinfo
	{
		inline constexpr std::size_t Size = 0x1d8;
		inline constexpr std::ptrdiff_t Start = 0x0;
		inline constexpr std::ptrdiff_t End = 0xc;
		inline constexpr std::ptrdiff_t Mins = 0x18;
		inline constexpr std::ptrdiff_t Maxs = 0x24;
		inline constexpr std::ptrdiff_t Extents = 0x30;
		inline constexpr std::ptrdiff_t Delta = 0x3c;
		inline constexpr std::ptrdiff_t InvDelta = 0x48;
		/// trace_t, 0x68 bytes
		inline constexpr std::ptrdiff_t Trace = 0x58;
		inline constexpr std::size_t TraceSize = 0x68;
		inline constexpr std::ptrdiff_t Contents = 0x128;
		inline constexpr std::ptrdiff_t IsPoint = 0x12c;
		inline constexpr std::ptrdiff_t IsSwept = 0x12d;
		inline constexpr std::ptrdiff_t Bsp = 0x130;
		inline constexpr std::ptrdiff_t DispStab = 0x138;
		inline constexpr std::ptrdiff_t CheckDepth = 0x14c;
		/// One per depth
		inline constexpr std::ptrdiff_t Count = 0x150;
		/// CUtlVector<int> per depth, 0x20 apart: memory, allocation count, grow size, size, elements
		inline constexpr std::ptrdiff_t BrushCounters = 0x158;
		inline constexpr std::ptrdiff_t DispCounters = 0x198;
		inline constexpr std::ptrdiff_t CounterStride = 0x20;
	}

	struct CollisionBinary
	{
		std::uintptr_t bspData = 0;
		/// CollisionBSPData_PreLoad(bsp), Load(name, bsp), CM_DispTreeLeafnum(bsp), FloodAreaConnections(bsp)
		std::uintptr_t preLoad = 0;
		std::uintptr_t load = 0;
		std::uintptr_t dispTreeLeafnum = 0;
		std::uintptr_t floodAreas = 0;
		/// CMapLoadHelper::Init(model, name) and Shutdown(), and its open count
		std::uintptr_t helperInit = 0;
		std::uintptr_t helperShutdown = 0;
		std::uintptr_t helperOpen = 0;
		std::uintptr_t hunkAlloc = 0;
		std::uintptr_t hunkAllocName = 0;
		/// CM_CreateDispPhysCollide, which fills the single virtual terrain
		std::uintptr_t createDispPhysics = 0;
		/// DispCollTrees_Free(trees), and the tree count it frees
		std::uintptr_t freeDispTrees = 0;
		std::uintptr_t dispTreeCount = 0;
		std::uintptr_t dispCount = 0;
		std::uintptr_t dispTrees = 0;
		std::uintptr_t dispBounds = 0;
		/// The engine's IPhysicsCollision, and VCollideUnload's slot
		std::uintptr_t physCollision = 0;
		int collideUnloadSlot = 0;
		/// CM_UnsweptBoxTrace(info, ray, head, mask), CM_RecursiveHullCheckImpl<true/false>(info, num, p1f, p2f, p1, p2)
		std::uintptr_t unsweptTrace = 0;
		std::uintptr_t rayWalk = 0;
		std::uintptr_t boxWalk = 0;
		/// The "**empty**" csurface_t a trace starts with
		std::uintptr_t emptySurface = 0;
		/// CM_PointLeafnum_r(bsp, point, head)
		std::uintptr_t pointLeaf = 0;
		/// engine.dll's import of tier0's g_pMemAlloc, and the slot BeginTrace frees with
		std::uintptr_t memAllocImport = 0;
		int memFreeSlot = 0;

		/// boxTrace and pointContents are CM_BoxTrace and CM_PointContents
		static std::expected<CollisionBinary, std::string> Locate(const ModuleImage& image, std::uintptr_t boxTrace,
			std::uintptr_t pointContents);
	};
}
