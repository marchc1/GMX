#include "gmx/engine/bsp_insert_collision.h"

#include "gmx/engine/bsp_insert_shell.h"
#include "gmx/engine/map_files_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/world/chunk_compiler.h"
#include "gmx/memory/code.h"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <tuple>

namespace gmx::engine
{
	namespace
	{
		using BspFn = void (*)(void* bsp);
		using LoadFn = bool (*)(const char* name, void* bsp);
		using HelperInitFn = void (*)(void* model, const char* name);
		using HelperShutdownFn = void (*)();
		using HunkAllocFn = void* (*)(int size, bool clear);
		using HunkAllocNameFn = void* (*)(int size, const char* name, bool clear);
		using CreateDispPhysicsFn = void (*)(void* lump, int size);
		using FreeTreesFn = void (*)(void* trees);
		using CollideUnloadFn = void (*)(void* self, void* collide);
		using MemFreeFn = void (*)(void* self, void* memory);
		using UnsweptFn = void (*)(void* info, const std::byte* ray, int head, int mask);
		using WalkFn = void (*)(void* info, int num, float p1f, float p2f, const float* p1, const float* p2);
		using PointLeafFn = int (*)(void* bsp, const float* point, int head);

		// Ray_t
		constexpr std::ptrdiff_t RayStart = 0x0;
		constexpr std::ptrdiff_t RayDelta = 0x10;
		constexpr std::ptrdiff_t RayExtents = 0x30;
		constexpr std::ptrdiff_t RayIsRay = 0x40;
		constexpr std::ptrdiff_t RayIsSwept = 0x41;
		// trace_t
		constexpr std::ptrdiff_t TraceEnd = 0xc;
		constexpr std::ptrdiff_t TraceNormal = 0x18;
		constexpr std::ptrdiff_t TraceDistance = 0x24;
		constexpr std::ptrdiff_t TracePlaneType = 0x28;
		constexpr std::ptrdiff_t TracePlaneSigns = 0x29;
		constexpr std::ptrdiff_t TraceFraction = 0x2c;
		constexpr std::ptrdiff_t TraceContents = 0x30;
		constexpr std::ptrdiff_t TraceAllSolid = 0x36;
		constexpr std::ptrdiff_t TraceStartSolid = 0x37;
		constexpr std::ptrdiff_t TraceSurface = 0x40;
		constexpr std::size_t SurfaceSize = 0x10;
		constexpr int ContentsSolid = 1;

		struct State
		{
			CollisionBinary binary;
			std::vector<Detour> detours;
			HunkAllocFn originalAlloc = nullptr;
			HunkAllocNameFn originalAllocName = nullptr;
			CreateDispPhysicsFn originalCreateDispPhysics = nullptr;
			std::shared_mutex displacements;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		thread_local BspInsertCollision* loading = nullptr;

		template <class T>
		T Get(const std::byte* base, std::ptrdiff_t offset)
		{
			T value;
			std::memcpy(&value, base + offset, sizeof(T));
			return value;
		}

		template <class T>
		void Put(std::byte* base, std::ptrdiff_t offset, const T& value)
		{
			std::memcpy(base + offset, &value, sizeof(T));
		}

		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return reinterpret_cast<Fn>((*static_cast<void***>(object))[slot]);
		}

		template <class Fn>
		Fn At(std::uintptr_t address)
		{
			return reinterpret_cast<Fn>(address);
		}

		void* HunkAllocHook(int size, bool clear);
		void* HunkAllocNameHook(int size, const char* name, bool clear);

		void CreateDispPhysicsHook(void* lump, int size)
		{
			// a BSP-insert's displacement physics doesn't go in the map's virtual terrain
			if (loading)
				return;
			Current().originalCreateDispPhysics(lump, size);
		}

		/// A TraceInfo_t of this thread's, with brush and displacement counters sized for whichever BSP-insert it traces
		struct OwnTraceInfo
		{
			alignas(16) std::byte info[traceinfo::Size]{};
			std::vector<int> brushes;
			std::vector<int> displacements;

			OwnTraceInfo() { Put(info, traceinfo::CheckDepth, -1); }

			void Fit(std::size_t brushCount, std::size_t displacementCount)
			{
				bool cleared = false;
				if (brushes.size() < brushCount)
				{
					brushes.assign(brushCount, 0);
					cleared = true;
				}
				if (displacements.size() < std::max<std::size_t>(displacementCount, 1))
				{
					displacements.assign(std::max<std::size_t>(displacementCount, 1), 0);
					cleared = true;
				}
				if (!cleared)
					return;
				for (int depth = 0; depth < 2; ++depth)
				{
					Vector(traceinfo::BrushCounters + depth * traceinfo::CounterStride, brushes);
					Vector(traceinfo::DispCounters + depth * traceinfo::CounterStride, displacements);
				}
			}

			/// BeginTrace's check count, at depth 0
			void Begin()
			{
				Put(info, traceinfo::CheckDepth, 0);
				auto count = Get<int>(info, traceinfo::Count) + 1;
				if (count == 0)
				{
					count = 1;
					std::ranges::fill(brushes, 0);
					std::ranges::fill(displacements, 0);
				}
				Put(info, traceinfo::Count, count);
			}

			void End() { Put(info, traceinfo::CheckDepth, -1); }

		private:
			/// CUtlVector<int>: memory, allocation count, grow size, size, elements
			void Vector(std::ptrdiff_t at, std::vector<int>& values)
			{
				auto count = static_cast<int>(values.size());
				Put(info, at, values.data());
				Put(info, at + 0x8, count);
				Put(info, at + 0xc, 0);
				Put(info, at + 0x10, count);
				Put(info, at + 0x18, values.data());
			}
		};

		OwnTraceInfo& Own()
		{
			thread_local OwnTraceInfo own;
			return own;
		}

		struct DisplacementGlobals
		{
			int count = 0;
			void* trees = nullptr;
			void* bounds = nullptr;
			int treeCount = 0;
		};

		DisplacementGlobals ReadDisplacements()
		{
			const auto& binary = Current().binary;
			return {ReadAt<int>(binary.dispCount), ReadAt<void*>(binary.dispTrees), ReadAt<void*>(binary.dispBounds),
				ReadAt<int>(binary.dispTreeCount)};
		}

		void WriteDisplacements(const DisplacementGlobals& globals)
		{
			const auto& binary = Current().binary;
			std::memcpy(reinterpret_cast<void*>(binary.dispCount), &globals.count, sizeof(int));
			std::memcpy(reinterpret_cast<void*>(binary.dispTrees), &globals.trees, sizeof(void*));
			std::memcpy(reinterpret_cast<void*>(binary.dispBounds), &globals.bounds, sizeof(void*));
			std::memcpy(reinterpret_cast<void*>(binary.dispTreeCount), &globals.treeCount, sizeof(int));
		}

		/// IsPointInBox
		bool InBox(const float* point, const std::byte* mins, const std::byte* maxs)
		{
			for (std::ptrdiff_t axis = 0; axis < 3; ++axis)
			{
				if (point[axis] > Get<float>(maxs, axis * 4) || point[axis] < Get<float>(mins, axis * 4))
					return false;
			}
			return true;
		}
	}

	void* BspInsertHunkAlloc(std::size_t size)
	{
		// the hunk gives 16-byte aligned, cleared memory
		auto block = std::make_unique<std::byte[]>(size + 16);
		auto address = (reinterpret_cast<std::uintptr_t>(block.get()) + 15) & ~std::uintptr_t{15};
		loading->memory_.push_back(std::move(block));
		loading->bytes_ += size + 16;
		return reinterpret_cast<void*>(address);
	}

	namespace
	{
		void* HunkAllocHook(int size, bool clear)
		{
			if (loading)
				return BspInsertHunkAlloc(static_cast<std::size_t>(std::max(size, 0)));
			return Current().originalAlloc(size, clear);
		}

		void* HunkAllocNameHook(int size, const char* name, bool clear)
		{
			if (loading)
				return BspInsertHunkAlloc(static_cast<std::size_t>(std::max(size, 0)));
			return Current().originalAllocName(size, name, clear);
		}
	}

	std::shared_mutex& DisplacementLock()
	{
		return Current().displacements;
	}

	const std::byte* MainWorldCollide()
	{
		const auto* data = reinterpret_cast<const std::byte*>(Current().binary.bspData);
		if (!data)
			return nullptr;
		const auto* models = Get<const std::byte*>(data, bsp::Models);
		if (!models || Get<int>(data, bsp::ModelCount) < 1)
			return nullptr;
		return models + bsp::ModelCollide;
	}

	bool MapLoading()
	{
		const auto& binary = Current().binary;
		return binary.helperOpen && ReadAt<int>(binary.helperOpen) != 0;
	}

	std::expected<std::shared_ptr<BspInsertCollision>, std::string> BspInsertCollision::Load(const std::string& map,
		const std::filesystem::path& file)
	{
		auto& state = Current();
		const auto& binary = state.binary;
		if (!binary.bspData)
			return std::unexpected("insert collision isn't installed");
		if (ReadAt<int>(binary.helperOpen) != 0)
			return std::unexpected("a map is loading");

		std::shared_ptr<BspInsertCollision> bspInsert(new BspInsertCollision());
		bspInsert->map_ = map;
		bspInsert->file_ = file;
		bspInsert->bsp_ = std::make_unique<std::byte[]>(bsp::Size);
		bspInsert->bytes_ = bsp::Size;
		auto* data = bspInsert->bsp_.get();
		// the loader puts the entity text in a CUtlBuffer, which needs what its constructor set: its flags, overflow
		// functions and byte swapper, the same in every one
		const auto* live = reinterpret_cast<const std::byte*>(binary.bspData);
		std::memcpy(data + bsp::EntityFlags, live + bsp::EntityFlags, bsp::EntityTab - bsp::EntityFlags);
		std::memcpy(data + bsp::EntityOverflow, live + bsp::EntityOverflow, bsp::EntityFile - bsp::EntityOverflow);

		// the loader reads each material's $surfaceprop, and the map's own are in its pakfile
		MountBspInsertPakfile(map, file);
		auto name = std::format("maps/{}.bsp", map);
		{
			std::unique_lock lock(state.displacements);
			auto main = ReadDisplacements();
			WriteDisplacements({});
			loading = bspInsert.get();
			At<BspFn>(binary.preLoad)(data);
			At<HelperInitFn>(binary.helperInit)(nullptr, name.c_str());
			At<LoadFn>(binary.load)(name.c_str(), data);
			At<HelperShutdownFn>(binary.helperShutdown)();
			bool loaded = Get<int>(data, bsp::NodeCount) > 0 && Get<std::byte*>(data, bsp::Leafs);
			if (loaded)
			{
				At<BspFn>(binary.dispTreeLeafnum)(data);
				auto portals = Get<int>(data, bsp::PortalOpenCount);
				if (auto* open = Get<std::byte*>(data, bsp::PortalOpen); open && portals > 0)
					std::memset(open, 0, static_cast<std::size_t>(portals));
				At<BspFn>(binary.floodAreas)(data);
			}
			loading = nullptr;
			auto own = ReadDisplacements();
			bspInsert->displacements_ = {own.count, own.trees, own.bounds, own.treeCount};
			WriteDisplacements(main);
			if (!loaded)
				return std::unexpected(std::format("{} has no collision", name));
		}
		bspInsert->brushCount_ = Get<int>(data, bsp::BrushCount);

		auto sky = world::StockMapSkyOf(file);
		if (!sky)
			Log::Warning("insert {}: {}, its sky stays solid", map, sky.error());
		else if (sky->brushCount != static_cast<std::uint32_t>(bspInsert->brushCount_))
			Log::Warning("insert {}: {} has {} brushes, the engine loaded {}, its sky stays solid", map, file.string(),
				sky->brushCount, bspInsert->brushCount_);
		else
		{
			ShellArrays arrays{
				.leafs = Get<std::byte*>(data, bsp::Leafs),
				.leafCount = static_cast<std::uint32_t>(Get<int>(data, bsp::LeafCount)),
				.leafBrushes = Get<const std::uint16_t*>(data, bsp::LeafBrushes),
				.brushes = Get<std::byte*>(data, bsp::Brushes),
				.brushCount = static_cast<std::uint32_t>(bspInsert->brushCount_),
			};
			auto opened = OpenShell(arrays, sky->brushes, sky->skybox);
			if (!opened)
				Log::Warning("insert {}: {}, its sky stays solid", map, opened.error());
			else
				Log::Info("insert {}: opened its shell, {} sky and 3D skybox brushes and {} leaves", map, opened->brushes,
					opened->leaves);
		}
		if (auto additions = world::RegisteredMapAdditions(map); additions && !additions->mesh.Empty())
		{
			std::shared_ptr<const world::TriangleMesh> mesh(additions, &additions->mesh);
			// its materials' surfaces, from the texinfos made for them
			const auto* surfaces = Get<const std::byte*>(data, bsp::Surfaces);
			auto surfaceCount = Get<int>(data, bsp::SurfaceCount);
			for (const auto& material : mesh->materials)
			{
				int found = -1;
				for (int i = 0; surfaces && i < surfaceCount && found < 0; ++i)
				{
					const auto* surfaceName = Get<const char*>(surfaces + static_cast<std::ptrdiff_t>(i) * bsp::SurfaceSize, 0);
					if (surfaceName && _stricmp(surfaceName, material.c_str()) == 0)
						found = i;
				}
				if (found < 0)
					Log::Warning("insert {}: no texinfo for mesh material {}, it's traced as {}", map, material,
						surfaceCount > 0 ? "the first surface" : "no surface");
				bspInsert->meshSurfaces_.push_back(found);
			}
			bspInsert->meshTree_ = std::make_unique<world::MeshTraceTree>(std::move(mesh));
			bspInsert->bytes_ += bspInsert->meshTree_->Bytes();
		}
		Log::Info("insert {}: collision loaded, {} brushes, {} displacements, {} mesh triangles, {} blocks, {:.1f} MB", map,
			bspInsert->brushCount_, bspInsert->displacements_.count, bspInsert->meshTree_ ? bspInsert->meshTree_->Mesh().triangles.size() : 0,
			bspInsert->memory_.size(), static_cast<double>(bspInsert->bytes_) / (1024.0 * 1024.0));
		return bspInsert;
	}

	BspInsertCollision::~BspInsertCollision()
	{
		if (!bsp_)
			return;
		auto& state = Current();
		const auto& binary = state.binary;
		auto* data = bsp_.get();
		auto* physics = ReadAt<void*>(binary.physCollision);
		auto* models = Get<std::byte*>(data, bsp::Models);
		auto modelCount = Get<int>(data, bsp::ModelCount);
		if (physics && models)
		{
			for (int i = 0; i < modelCount; ++i)
				Virtual<CollideUnloadFn>(physics, binary.collideUnloadSlot)(physics, models + i * bsp::ModelSize + bsp::ModelCollide);
		}
		if (auto* text = Get<void*>(data, bsp::EntityMemory))
		{
			// the entity text's CUtlBuffer, which tier0 allocated
			auto* memAlloc = *ReadAt<void**>(binary.memAllocImport);
			Virtual<MemFreeFn>(memAlloc, binary.memFreeSlot)(memAlloc, text);
		}
		if (displacements_.trees)
		{
			std::unique_lock lock(state.displacements);
			auto main = ReadDisplacements();
			WriteDisplacements({displacements_.count, displacements_.trees, displacements_.bounds, displacements_.treeCount});
			At<FreeTreesFn>(binary.freeDispTrees)(displacements_.trees);
			WriteDisplacements(main);
		}
		Log::Info("insert {}: collision freed", map_);
	}

	void BspInsertCollision::Trace(const std::byte* ray, int mask, std::byte* trace) const
	{
		const auto& state = Current();
		const auto& binary = state.binary;
		auto& own = Own();
		own.Fit(static_cast<std::size_t>(brushCount_) + 1, static_cast<std::size_t>(displacements_.count));
		auto* info = own.info;
		auto* data = bsp_.get();

		// as CM_BoxTrace starts one
		std::memset(info + traceinfo::Trace, 0, traceinfo::TraceSize);
		Put(info, traceinfo::Trace + TraceFraction, 1.0f);
		std::memcpy(info + traceinfo::Trace + TraceSurface, reinterpret_cast<const void*>(binary.emptySurface), SurfaceSize);
		Put(info, traceinfo::Bsp, data);
		if (Get<int>(data, bsp::NodeCount) == 0)
		{
			std::memcpy(trace, info + traceinfo::Trace, traceinfo::TraceSize);
			return;
		}
		std::memset(info + traceinfo::DispStab, 0, 16);
		Put(info, traceinfo::Contents, mask);
		std::array<float, 3> start, delta, extents;
		std::memcpy(start.data(), ray + RayStart, sizeof(start));
		std::memcpy(delta.data(), ray + RayDelta, sizeof(delta));
		std::memcpy(extents.data(), ray + RayExtents, sizeof(extents));
		std::array<float, 3> end, mins, inverse;
		for (std::size_t axis = 0; axis < 3; ++axis)
		{
			end[axis] = start[axis] + delta[axis];
			mins[axis] = -extents[axis];
			inverse[axis] = delta[axis] != 0.0f ? 1.0f / delta[axis] : FLT_MAX;
		}
		Put(info, traceinfo::Start, start);
		Put(info, traceinfo::End, end);
		Put(info, traceinfo::Mins, mins);
		Put(info, traceinfo::Maxs, extents);
		Put(info, traceinfo::Extents, extents);
		Put(info, traceinfo::Delta, delta);
		Put(info, traceinfo::InvDelta, inverse);
		auto isRay = Get<std::uint8_t>(ray, RayIsRay);
		auto isSwept = Get<std::uint8_t>(ray, RayIsSwept);
		Put(info, traceinfo::IsPoint, isRay);
		Put(info, traceinfo::IsSwept, isSwept);

		auto walk = [&] {
			own.Begin();
			if (!isSwept)
				At<UnsweptFn>(binary.unsweptTrace)(info, ray, 0, mask);
			else
			{
				auto* from = reinterpret_cast<const float*>(info + traceinfo::Start);
				auto* to = reinterpret_cast<const float*>(info + traceinfo::End);
				At<WalkFn>(isRay ? binary.rayWalk : binary.boxWalk)(info, 0, 0.0f, 1.0f, from, to);
			}
			own.End();
		};
		if (displacements_.count > 0)
		{
			// the walkers test displacements through the globals
			std::unique_lock lock(Current().displacements);
			auto main = ReadDisplacements();
			WriteDisplacements({main.count, displacements_.trees, displacements_.bounds, main.treeCount});
			walk();
			WriteDisplacements(main);
		}
		else
			walk();
		std::memcpy(trace, info + traceinfo::Trace, traceinfo::TraceSize);
		if (meshTree_ && (mask & ContentsSolid))
			TraceMesh(start, delta, extents, trace);
	}

	void BspInsertCollision::TraceMesh(const std::array<float, 3>& start, const std::array<float, 3>& delta,
		const std::array<float, 3>& extents, std::byte* trace) const
	{
		math::Vector3d from{start[0], start[1], start[2]};
		math::Vector3d by{delta[0], delta[1], delta[2]};
		auto hit = meshTree_->Sweep(from, by, {extents[0], extents[1], extents[2]});
		if (!hit || (!hit->startSolid && hit->fraction >= Get<float>(trace, TraceFraction)))
			return;
		auto fraction = static_cast<float>(hit->fraction);
		bool still = by.x == 0.0 && by.y == 0.0 && by.z == 0.0;
		if (hit->startSolid)
		{
			Put(trace, TraceStartSolid, true);
			if (still)
				Put(trace, TraceAllSolid, true);
		}
		Put(trace, TraceFraction, fraction);
		Put(trace, TraceEnd, std::array<float, 3>{start[0] + delta[0] * fraction, start[1] + delta[1] * fraction, start[2] + delta[2] * fraction});
		const auto& n = hit->normal;
		Put(trace, TraceNormal, std::array<float, 3>{static_cast<float>(n.x), static_cast<float>(n.y), static_cast<float>(n.z)});
		Put(trace, TraceDistance, static_cast<float>(hit->distance));
		// cplane_t's type: an axis, or the one it's nearest plus 3
		std::uint8_t type = 0;
		for (std::uint8_t axis = 0; axis < 3; ++axis)
		{
			if (std::abs(n[axis]) > std::abs(n[type]))
				type = axis;
		}
		if (std::abs(n[type]) != 1.0)
			type = static_cast<std::uint8_t>(type + 3);
		Put(trace, TracePlaneType, type);
		Put(trace, TracePlaneSigns, static_cast<std::uint8_t>((n.x < 0.0 ? 1 : 0) | (n.y < 0.0 ? 2 : 0) | (n.z < 0.0 ? 4 : 0)));
		Put(trace, TraceContents, ContentsSolid);
		auto material = meshTree_->Mesh().triangles[hit->triangle].material;
		auto surface = material < meshSurfaces_.size() ? meshSurfaces_[material] : -1;
		const auto* surfaces = Get<const std::byte*>(bsp_.get(), bsp::Surfaces);
		if (surface < 0 && Get<int>(bsp_.get(), bsp::SurfaceCount) > 0)
			surface = 0;
		if (surfaces && surface >= 0)
			std::memcpy(trace + TraceSurface, surfaces + static_cast<std::ptrdiff_t>(surface) * bsp::SurfaceSize, SurfaceSize);
	}

	int BspInsertCollision::MeshSurfaceProp(std::uint32_t material) const
	{
		if (material >= meshSurfaces_.size() || meshSurfaces_[material] < 0)
			return -1;
		return SurfaceProp(meshSurfaces_[material]);
	}

	const std::byte* BspInsertCollision::WorldCollide() const
	{
		const auto* data = bsp_.get();
		const auto* models = Get<const std::byte*>(data, bsp::Models);
		if (!models || Get<int>(data, bsp::ModelCount) < 1)
			return nullptr;
		return models + bsp::ModelCollide;
	}

	int BspInsertCollision::SurfaceProp(int texdata) const
	{
		const auto* data = bsp_.get();
		const auto* surfaces = Get<const std::byte*>(data, bsp::Surfaces);
		if (!surfaces || texdata < 0 || texdata >= Get<int>(data, bsp::SurfaceCount))
			return -1;
		return Get<std::int16_t>(surfaces + static_cast<std::ptrdiff_t>(texdata) * bsp::SurfaceSize, bsp::SurfaceProps);
	}

	std::vector<HullBrush> BspInsertCollision::WorldBrushes(int contents) const
	{
		const auto* data = bsp_.get();
		const auto* models = Get<const std::byte*>(data, bsp::Models);
		const auto* nodes = Get<const std::byte*>(data, bsp::Nodes);
		const auto* leafs = Get<const std::byte*>(data, bsp::Leafs);
		const auto* leafBrushes = Get<const std::uint16_t*>(data, bsp::LeafBrushes);
		const auto* brushes = Get<const std::byte*>(data, bsp::Brushes);
		const auto* sides = Get<const std::byte*>(data, bsp::BrushSides);
		const auto* boxes = Get<const std::byte*>(data, bsp::BoxBrushes);
		auto nodeCount = Get<int>(data, bsp::NodeCount);
		auto leafCount = Get<int>(data, bsp::LeafCount);
		if (!models || Get<int>(data, bsp::ModelCount) < 1 || !nodes || !leafs || !leafBrushes || !brushes)
			return {};

		// VisitLeaves_r: every brush in a leaf under the world's head node
		std::vector<bool> inWorld(static_cast<std::size_t>(brushCount_), false);
		std::vector<int> open{Get<int>(models, bsp::ModelHeadNode)};
		while (!open.empty())
		{
			auto node = open.back();
			open.pop_back();
			if (node < 0)
			{
				auto leaf = -1 - node;
				if (leaf >= leafCount)
					continue;
				const auto* record = leafs + static_cast<std::ptrdiff_t>(leaf) * bsp::LeafSize;
				auto first = Get<std::uint16_t>(record, bsp::LeafFirstBrush);
				auto count = Get<std::uint16_t>(record, bsp::LeafBrushCount);
				for (int i = 0; i < count; ++i)
				{
					auto brush = leafBrushes[first + i];
					if (brush < inWorld.size())
						inWorld[brush] = true;
				}
				continue;
			}
			if (node >= nodeCount)
				continue;
			const auto* record = nodes + static_cast<std::ptrdiff_t>(node) * bsp::NodeSize;
			open.push_back(Get<int>(record, bsp::NodeChildren));
			open.push_back(Get<int>(record, bsp::NodeChildren + 4));
		}

		std::vector<HullBrush> found;
		for (int b = 0; b < brushCount_; ++b)
		{
			const auto* brush = brushes + static_cast<std::ptrdiff_t>(b) * bsp::BrushSize;
			if (!inWorld[static_cast<std::size_t>(b)] || !(Get<int>(brush, 0) & contents))
				continue;
			HullBrush hull{b, {}};
			auto sideCount = Get<int>(brush, 4);
			auto index = Get<int>(brush, 8);
			if (sideCount == -1)
			{
				// a box: its six sides
				const auto* box = boxes + static_cast<std::ptrdiff_t>(index) * bsp::BoxBrushSize;
				for (int axis = 0; axis < 3; ++axis)
				{
					float normal[3] = {};
					normal[axis] = 1.0f;
					hull.planes.insert(hull.planes.end(), {normal[0], normal[1], normal[2], Get<float>(box, 0x10 + axis * 4)});
					hull.planes.insert(hull.planes.end(), {-normal[0], -normal[1], -normal[2], -Get<float>(box, axis * 4)});
				}
			}
			else
			{
				for (int i = 0; i < sideCount; ++i)
				{
					const auto* side = sides + (static_cast<std::ptrdiff_t>(index) + i) * bsp::BrushSideSize;
					if (Get<std::uint16_t>(side, bsp::BrushSideBevel))
						continue;
					const auto* plane = Get<const std::byte*>(side, 0);
					hull.planes.insert(hull.planes.end(), {Get<float>(plane, 0), Get<float>(plane, 4), Get<float>(plane, 8),
						Get<float>(plane, 0xc)});
				}
			}
			if (!hull.planes.empty())
				found.push_back(std::move(hull));
		}
		return found;
	}

	int BspInsertCollision::Contents(const math::Vector3f& at) const
	{
		const auto& binary = Current().binary;
		auto* data = bsp_.get();
		if (Get<int>(data, bsp::NodeCount) == 0)
			return 0;
		const float point[3] = {at.x, at.y, at.z};
		auto leaf = At<PointLeafFn>(binary.pointLeaf)(data, point, 0);
		const auto* record = Get<std::byte*>(data, bsp::Leafs) + static_cast<std::ptrdiff_t>(leaf) * bsp::LeafSize;
		auto contents = Get<int>(record, 0);
		auto first = Get<std::uint16_t>(record, bsp::LeafFirstBrush);
		auto count = Get<std::uint16_t>(record, bsp::LeafBrushCount);
		const auto* leafBrushes = Get<const std::uint16_t*>(data, bsp::LeafBrushes);
		const auto* brushes = Get<std::byte*>(data, bsp::Brushes);
		const auto* sides = Get<std::byte*>(data, bsp::BrushSides);
		const auto* boxes = Get<std::byte*>(data, bsp::BoxBrushes);
		// CM_PointContents: the leaf's contents, and every brush in it the point is inside
		for (int i = 0; i < count; ++i)
		{
			const auto* brush = brushes + leafBrushes[first + i] * bsp::BrushSize;
			auto brushContents = Get<int>(brush, 0);
			auto sideCount = Get<int>(brush, 4);
			auto index = Get<int>(brush, 8);
			bool inside;
			if (sideCount == -1)
			{
				const auto* box = boxes + static_cast<std::ptrdiff_t>(index) * bsp::BoxBrushSize;
				inside = InBox(point, box, box + 0x10);
			}
			else if (sideCount == 0)
				inside = false;
			else if (sideCount < 0)
				inside = true;
			else
			{
				inside = true;
				for (int s = 0; s < sideCount && inside; ++s)
				{
					const auto* plane = Get<const std::byte*>(sides, (static_cast<std::ptrdiff_t>(index) + s) * bsp::BrushSideSize);
					float d = point[1] * Get<float>(plane, 4);
					d += point[0] * Get<float>(plane, 0);
					d += point[2] * Get<float>(plane, 8);
					d -= Get<float>(plane, 0xc);
					inside = !(d > 0.0f);
				}
			}
			if (inside)
				contents |= brushContents;
		}
		return contents;
	}

	std::expected<std::shared_ptr<const world::CollisionPiece>, std::string> BspInsertPieces::BspInsertCollision(
		const world::BspInsertPlacement& bspInsert)
	{
		std::shared_ptr<const engine::BspInsertCollision> collision;
		if (auto known = loaded_.find(bspInsert.map); known != loaded_.end())
		{
			collision = known->second.collision;
			known->second.used = ++uses_;
		}
		else
		{
			auto path = catalog_.PathOf(bspInsert.map);
			if (!path)
				return std::unexpected(std::format("{}: {}", bspInsert.map, path.error()));
			auto loaded = engine::BspInsertCollision::Load(bspInsert.map, *path);
			if (!loaded)
				return std::unexpected(std::format("{}: {}", bspInsert.map, loaded.error()));
			collision = std::move(*loaded);
			loaded_.emplace(bspInsert.map, Loaded{collision, ++uses_});
			Trim();
		}
		return std::make_shared<BspInsertPiece>(std::move(collision), bspInsert);
	}

	std::expected<world::GeneratedMap, std::string> BspInsertPieces::Generated(const world::ChunkContent& content,
		const math::Vector3d& origin, const world::SkyLight* sky)
	{
		auto compiled = world::CompileChunk(content, origin, sky);
		if (!compiled)
			return std::unexpected(compiled.error());
		auto hash = compiled->hash;
		// a mesh is lit among its neighbours: a map of its own. Brushes alone share theirs with chunks like them
		if (!compiled->mesh.Empty() || !compiled->props.empty())
		{
			for (double at : {origin.x, origin.y, origin.z})
			{
				std::uint8_t bytes[sizeof(double)];
				std::memcpy(bytes, &at, sizeof(at));
				for (auto byte : bytes)
					hash = (hash ^ byte) * 1099511628211ull;
			}
		}
		auto name = std::format("gmx_chunk_{:016x}", hash);
		generated_.insert(name);
		world::GeneratedMap made{name, compiled->bounds};
		bool added = !compiled->mesh.Empty() || !compiled->props.empty();
		if (world::RegisteredMapFile(name) && (!added || world::RegisteredMapAdditions(name)))
			return made;
		auto cache = GameCacheFolder();
		if (!cache)
			return std::unexpected("no file system for the cache");
		auto folder = *cache / "chunks";
		std::error_code error;
		std::filesystem::create_directories(folder, error);
		if (error)
			return std::unexpected(std::format("can't make {}: {}", folder.string(), error.message()));
		auto path = folder / (name + ".bsp");
		if (std::filesystem::file_size(path, error) != compiled->bsp.size() || error)
		{
			auto part = path;
			part += ".part";
			{
				std::ofstream out(part, std::ios::binary | std::ios::trunc);
				out.write(reinterpret_cast<const char*>(compiled->bsp.data()), static_cast<std::streamsize>(compiled->bsp.size()));
				if (!out)
					return std::unexpected(std::format("can't write {}", part.string()));
			}
			std::filesystem::rename(part, path, error);
			if (error)
				return std::unexpected(std::format("can't write {}: {}", path.string(), error.message()));
		}
		std::shared_ptr<const world::MapAdditions> additions;
		if (added)
			additions = std::make_shared<const world::MapAdditions>(world::MapAdditions{std::move(compiled->mesh), std::move(compiled->props)});
		world::RegisterMapFile(name, path, std::move(additions));
		return made;
	}

	void BspInsertPieces::Trim()
	{
		// maps a piece still holds can't go
		auto idle = [](const Loaded& loaded) { return loaded.collision.use_count() == 1; };
		auto bytes = [&] {
			std::size_t total = 0;
			for (const auto& [map, loaded] : loaded_)
				total += idle(loaded) ? loaded.collision->Bytes() : 0;
			return total;
		};
		while (bytes() > budget_)
		{
			auto oldest = loaded_.end();
			for (auto it = loaded_.begin(); it != loaded_.end(); ++it)
			{
				if (idle(it->second) && (oldest == loaded_.end() || it->second.used < oldest->second.used))
					oldest = it;
			}
			if (generated_.contains(oldest->first))
				world::ForgetMapAdditions(oldest->first);
			loaded_.erase(oldest);
		}
	}

	std::expected<void, std::string> InstallBspInsertCollision(const CollisionBinary& binary)
	{
		auto& state = Current();
		state.binary = binary;
		for (auto [target, hook, original] : {
				 std::tuple{binary.hunkAlloc, reinterpret_cast<void*>(&HunkAllocHook), reinterpret_cast<void**>(&state.originalAlloc)},
				 std::tuple{binary.hunkAllocName, reinterpret_cast<void*>(&HunkAllocNameHook),
					 reinterpret_cast<void**>(&state.originalAllocName)},
				 std::tuple{binary.createDispPhysics, reinterpret_cast<void*>(&CreateDispPhysicsHook),
					 reinterpret_cast<void**>(&state.originalCreateDispPhysics)},
			 })
		{
			auto detour = Detour::Create(reinterpret_cast<void*>(target), hook);
			if (!detour)
			{
				state.detours.clear();
				return std::unexpected(detour.error());
			}
			*original = detour->Original<void*>();
			state.detours.push_back(std::move(*detour));
		}
		for (auto& detour : state.detours)
		{
			if (auto enabled = detour.Enable(); !enabled)
			{
				state.detours.clear();
				return enabled;
			}
		}
		return {};
	}
}
