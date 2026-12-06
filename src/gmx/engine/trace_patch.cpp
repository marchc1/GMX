#include "gmx/engine/trace_patch.h"

#include "gmx/engine/chunk_streaming.h"
#include "gmx/engine/collision_binary.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/bsp_insert_collision.h"
#include "gmx/engine/bsp_insert_shell.h"
#include "gmx/log.h"
#include "gmx/engine/map_bounds.h"
#include "gmx/engine/partition_patch.h"
#include "gmx/world/bsp_insert_generators.h"
#include "gmx/world/world.h"
#include "gmx/hooking/detour.h"
#include "gmx/level/level_trace.h"
#include "gmx/vphysics/level_physics.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"
#include "gmx/platform/rtti.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <shared_mutex>
#include <format>
#include <optional>
#include <tuple>
#include <vector>

namespace gmx::engine
{
	namespace
	{
		// IEngineTrace: GetPointContents, GetPointContents_Collideable, ClipRayToEntity, ClipRayToCollideable
		constexpr int ClipRayToCollideableSlot = 3;

		// Up to the trace's start and end: CM_ClearTrace, startpos = m_Start + m_StartOffset, endpos = startpos + m_Delta
		constexpr const char* ClipPattern =
			"40 53 55 57 41 54 41 55 41 56 41 57 48 83 EC 50 48 8B AC 24 B0 00 00 00 4C 8B E1 48 8B CD 4D 8B F1 45 8B E8 "
			"4C 8B FA E8 ?? ?? ?? ?? F3 41 0F 10 57 20 49 8B CE F3 41 0F 58 17 F3 0F 11 55 00 F3 41 0F 10 4F 24 "
			"F3 41 0F 58 4F 04 F3 0F 11 4D 04 F3 41 0F 10 47 28 F3 41 0F 58 47 08 F3 0F 11 45 08 F3 41 0F 58 57 10";

		constexpr std::size_t ClearTraceCall = 39;

		// IEngineTrace::TraceRay, and in it the world trace: CM_BoxTrace(ray, 0, mask, true, trace)
		constexpr int TraceRaySlot = 4;
		constexpr const char* WorldTraceCallPattern = "41 B1 01 48 89 7C 24 20 45 8B C5 33 D2 48 8B CE 48 8B D8 E8";
		constexpr std::size_t WorldTraceCall = 19;
		constexpr const char* BoxTracePattern =
			"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 56 48 83 EC 40 45 0F B6 F1 41 8B E8 8B F2 48 8B F9 E8";

		// IEngineTrace::GetPointContents, and in it the world's: CM_PointContents(point, 0)
		constexpr int GetPointContentsSlot = 0;
		constexpr const char* WorldContentsCallPattern = "33 D2 48 8B CD 4D 8B F0 E8";
		constexpr std::size_t WorldContentsCall = 8;
		constexpr const char* PointContentsPattern = "40 55 48 83 EC 40 83 3D ?? ?? ?? ?? 00 48 8B E9 75 08 33 C0";

		// Ray_t
		constexpr std::ptrdiff_t RayStart = 0x0;
		constexpr std::ptrdiff_t RayDelta = 0x10;
		constexpr std::ptrdiff_t RayStartOffset = 0x20;
		constexpr std::ptrdiff_t RayExtents = 0x30;
		constexpr std::ptrdiff_t RayIsSwept = 0x41;
		constexpr std::size_t RaySize = 0x50;

		// trace_t
		constexpr std::ptrdiff_t TraceStart = 0x0;
		constexpr std::ptrdiff_t TraceEnd = 0xC;
		constexpr std::ptrdiff_t TraceNormal = 0x18;
		constexpr std::ptrdiff_t TraceDistance = 0x24;
		constexpr std::ptrdiff_t TracePlaneType = 0x28;
		constexpr std::ptrdiff_t TracePlaneSigns = 0x29;
		constexpr std::ptrdiff_t TraceFraction = 0x2C;
		constexpr std::ptrdiff_t TraceContents = 0x30;
		constexpr std::ptrdiff_t TraceAllSolid = 0x36;
		constexpr std::ptrdiff_t TraceStartSolid = 0x37;
		constexpr std::ptrdiff_t TraceFractionLeftSolid = 0x38;
		/// csurface_t at 0x40: name, surfaceProps and flags
		constexpr std::ptrdiff_t TraceSurfaceName = 0x40;
		constexpr std::ptrdiff_t TraceSurfaceProps = 0x48;
		constexpr std::ptrdiff_t TraceSurfaceFlags = 0x4A;
		constexpr std::ptrdiff_t TraceSurfaceEnd = 0x50;
		/// What CM_BoxTrace fills
		constexpr std::size_t BspInsertTraceSize = 0x68;

		constexpr std::uint8_t PlaneZ = 2;
		constexpr int ContentsSolid = 1;
		constexpr unsigned ContentsHitbox = 0x40000000;
		constexpr std::uint16_t SurfSky = 0x4;

		/// SkyOnMiss scopes alive on this thread
		thread_local int skyOnMiss = 0;

		// MAX_COORD_INTEGER: anything inside is a trace vanilla can make, and keeps its stock result
		constexpr double StockWorldExtent = 16384.0;
		constexpr partition::Bounds StockWorld{{-StockWorldExtent, -StockWorldExtent, -StockWorldExtent},
			{StockWorldExtent, StockWorldExtent, StockWorldExtent}};

		using ClipFn = void (*)(void* self, const std::byte* ray, unsigned mask, void* collideable, std::byte* trace);
		using BoxTraceFn = void (*)(const std::byte* ray, int headNode, int mask, bool computeEndpoint, std::byte* trace);
		using ClearTraceFn = void (*)(std::byte* trace);
		using PointContentsFn = int (*)(const float* point, int headNode);

		struct State
		{
			std::vector<Detour> detours;
			ClipFn original = nullptr;
			BoxTraceFn originalBoxTrace = nullptr;
			ClearTraceFn clearTrace = nullptr;
			PointContentsFn originalPointContents = nullptr;
			/// Client: stock unless the client has a frame
			bool client = false;
			std::atomic<CollideableToOriginFn> toOrigin = nullptr;
			std::atomic<CollideableBackFn> back = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		math::Vector3d DoubleAt(const std::byte* base, std::ptrdiff_t offset)
		{
			std::array<float, 3> v;
			std::memcpy(v.data(), base + offset, sizeof(v));
			return {v[0], v[1], v[2]};
		}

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

		/// A trace in world space, put where its caller wants it: in its frame, if it's in one
		void PutTrace(std::byte* trace, const math::Vector3d& startPos, const math::Vector3d& delta, double distanceShift)
		{
			auto frame = FrameOrigin().value_or(math::Vector3d{});
			auto fraction = Get<float>(trace, TraceFraction);
			Put(trace, TraceStart, mirror::Narrow(startPos - frame));
			Put(trace, TraceEnd, mirror::Narrow(startPos + delta * static_cast<double>(fraction) - frame));
			auto normal = DoubleAt(trace, TraceNormal);
			Put(trace, TraceDistance, static_cast<float>(Get<float>(trace, TraceDistance) + distanceShift - math::Dot(normal, frame)));
		}

		/// A copy of the ray, starting at start
		void RayFrom(const std::byte* ray, const math::Vector3d& start, const math::Vector3d& delta, std::byte* copy)
		{
			std::memcpy(copy, ray, RaySize);
			Put(copy, RayStart, mirror::Narrow(start));
			Put(copy, RayDelta, mirror::Narrow(delta));
			Put(copy, RayIsSwept, math::LengthSqr(delta) != 0.0);
		}

		void ClipHook(void* self, const std::byte* ray, unsigned mask, void* collideable, std::byte* trace)
		{
			auto& state = Current();
			auto doubles = DoubleRay(reinterpret_cast<const float*>(ray + RayStart), reinterpret_cast<const float*>(ray + RayDelta));
			auto start = doubles ? doubles->start : DoubleAt(ray, RayStart);
			auto delta = doubles ? doubles->delta : DoubleAt(ray, RayDelta);
			auto startPos = start + DoubleAt(ray, RayStartOffset);
			alignas(16) std::byte moved[RaySize];

			auto toOrigin = state.toOrigin.load();
			math::Vector3d origin;
			bool hitboxes = false;
			if (!toOrigin || !collideable || !toOrigin(collideable, &origin, &hitboxes))
			{
				if (!FrameOrigin())
					return state.original(self, ray, mask, collideable, trace);
				// in a frame, the rest of the world still wants the ray where it is
				RayFrom(ray, start, delta, moved);
				state.original(self, moved, mask, collideable, trace);
				return PutTrace(trace, startPos, delta, 0.0);
			}

			RayFrom(ray, start - origin, delta, moved);
			// hitboxes are posed by game code, which only poses them at the origin where the owner says so
			state.original(self, moved, hitboxes ? mask : mask & ~ContentsHitbox, collideable, trace);
			state.back.load()(collideable);
			PutTrace(trace, startPos, delta, math::Dot(DoubleAt(trace, TraceNormal), origin));
		}

		/// The ray's whole swept box, in double where its caller has the doubles
		partition::Bounds SweptBox(const std::byte* ray, math::Vector3d& start, math::Vector3d& delta)
		{
			auto doubles = DoubleRay(reinterpret_cast<const float*>(ray + RayStart), reinterpret_cast<const float*>(ray + RayDelta));
			start = doubles ? doubles->start : DoubleAt(ray, RayStart);
			delta = doubles ? doubles->delta : DoubleAt(ray, RayDelta);
			auto extents = DoubleAt(ray, RayExtents);
			auto end = start + delta;
			math::Vector3d lo{std::min(start.x, end.x), std::min(start.y, end.y), std::min(start.z, end.z)};
			math::Vector3d hi{std::max(start.x, end.x), std::max(start.y, end.y), std::max(start.z, end.z)};
			return {lo - extents, hi + extents};
		}

		/// A frame at the origin is no frame
		std::optional<math::Vector3d> MovedFrame()
		{
			auto frame = FrameOrigin();
			if (frame && frame->x == 0.0 && frame->y == 0.0 && frame->z == 0.0)
				return std::nullopt;
			return frame;
		}

		/// The BSP's part of a world trace
		void TraceBsp(const std::byte* ray, int headNode, int mask, bool computeEndpoint, std::byte* trace,
			const math::Vector3d& start, const math::Vector3d& delta, const partition::Bounds& swept)
		{
			auto& state = Current();
			auto map = MapBounds();
			auto startPos = start + DoubleAt(ray, RayStartOffset);
			bool world = !map || headNode != 0 || partition::Overlaps(swept, *map) || partition::Overlaps(swept, StockWorld);
			if (world && !MovedFrame())
				return state.originalBoxTrace(ray, headNode, mask, computeEndpoint, trace);
			if (world)
			{
				alignas(16) std::byte moved[RaySize];
				RayFrom(ray, start, delta, moved);
				{
					// world points from here in
					QueryFrame absolute(math::Vector3d{});
					state.originalBoxTrace(moved, headNode, mask, computeEndpoint, trace);
				}
				return PutTrace(trace, startPos, delta, 0.0);
			}

			state.clearTrace(trace);
			PutTrace(trace, startPos, delta, 0.0);
		}

		/// PlaneTypeForNormal and SignbitsForPlane
		void PutPlaneKind(std::byte* trace, const math::Vector3d& normal)
		{
			std::uint8_t type = 3;
			double largest = 0.0;
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				double size = std::abs(normal[axis]);
				if (size == 1.0)
				{
					type = static_cast<std::uint8_t>(axis);
					break;
				}
				if (size > largest)
				{
					largest = size;
					type = static_cast<std::uint8_t>(3 + axis);
				}
			}
			auto signs = static_cast<std::uint8_t>((normal.x < 0.0 ? 1 : 0) | (normal.y < 0.0 ? 2 : 0) | (normal.z < 0.0 ? 4 : 0));
			Put(trace, TracePlaneType, type);
			Put(trace, TracePlaneSigns, signs);
		}

		/// The BSP-inserts' part, where it's nearer than what's found so far. Each is traced in its own coordinates
		void TraceBspInserts(const std::byte* ray, int mask, std::byte* trace, const math::Vector3d& start, const math::Vector3d& delta,
			const partition::Bounds& swept)
		{
			auto chunks = LoadedChunks();
			if (!chunks || chunks->pieces.empty())
				return;
			auto startPos = start + DoubleAt(ray, RayStartOffset);
			chunks->ForEachPieceTouching(swept, [&](const auto& piece) {
				const auto* bspInsert = dynamic_cast<const BspInsertPiece*>(&piece);
				if (!bspInsert)
					return;
				int turns = bspInsert->QuarterTurns();
				alignas(16) std::byte local[RaySize];
				RayFrom(ray, gmx::world::QuarterTurned(start - bspInsert->Origin(), -turns), gmx::world::QuarterTurned(delta, -turns), local);
				if (turns % 2 != 0)
				{
					auto extents = DoubleAt(ray, RayExtents);
					Put(local, RayExtents, mirror::Narrow(math::Vector3d{extents.y, extents.x, extents.z}));
				}
				Put(local, RayStartOffset, mirror::Narrow(gmx::world::QuarterTurned(DoubleAt(ray, RayStartOffset), -turns)));

				alignas(16) std::byte hit[BspInsertTraceSize];
				bspInsert->Collision().Trace(local, mask, hit);
				bool startSolid = Get<bool>(hit, TraceStartSolid);
				bool allSolid = Get<bool>(hit, TraceAllSolid);
				bool wasStartSolid = Get<bool>(trace, TraceStartSolid);
				if (startSolid)
					Put(trace, TraceStartSolid, true);
				if (allSolid)
					Put(trace, TraceAllSolid, true);
				if (Get<float>(hit, TraceFraction) >= Get<float>(trace, TraceFraction) && !allSolid)
				{
					// starting in one of its brushes: that brush's plane and contents, as CM_BoxTrace gives them
					if (startSolid && !wasStartSolid)
					{
						std::memcpy(trace + TraceNormal, hit + TraceNormal, TraceFraction - TraceNormal);
						std::memcpy(trace + TraceContents, hit + TraceContents, sizeof(std::int32_t));
						auto normal = gmx::world::QuarterTurned(DoubleAt(hit, TraceNormal), turns);
						if (turns != 0)
						{
							Put(trace, TraceNormal, mirror::Narrow(normal));
							PutPlaneKind(trace, normal);
						}
						PutTrace(trace, startPos, delta, math::Dot(normal, bspInsert->Origin()));
					}
					return;
				}
				// the BSP-insert's plane, fraction, contents and surface
				std::memcpy(trace + TraceNormal, hit + TraceNormal, TraceAllSolid - TraceNormal);
				std::memcpy(trace + TraceFractionLeftSolid, hit + TraceFractionLeftSolid, TraceSurfaceEnd - TraceFractionLeftSolid);
				auto normal = gmx::world::QuarterTurned(DoubleAt(hit, TraceNormal), turns);
				if (turns != 0)
				{
					Put(trace, TraceNormal, mirror::Narrow(normal));
					PutPlaneKind(trace, normal);
				}
				PutTrace(trace, startPos, delta, math::Dot(normal, bspInsert->Origin()));
			});
		}

		/// The GMX map's world, where it's nearer than what's found so far
		void TraceLevel(const level::Level& level, const std::byte* ray, int mask, std::byte* trace, const math::Vector3d& start,
			const math::Vector3d& delta)
		{
			auto hit = level::Trace(level, start, delta, DoubleAt(ray, RayExtents), static_cast<std::uint32_t>(mask));
			if (hit.startSolid)
				Put(trace, TraceStartSolid, true);
			if (hit.allSolid)
				Put(trace, TraceAllSolid, true);
			if (hit.fraction >= Get<float>(trace, TraceFraction) && !hit.allSolid)
			{
				if (hit.startSolid)
					Put(trace, TraceContents, static_cast<int>(hit.contents));
				return;
			}
			Put(trace, TraceNormal, mirror::Narrow(hit.normal));
			Put(trace, TraceDistance, 0.0f);
			PutPlaneKind(trace, hit.normal);
			Put(trace, TraceFraction, static_cast<float>(hit.fraction));
			Put(trace, TraceContents, static_cast<int>(hit.contents));
			Put(trace, TraceFractionLeftSolid, static_cast<float>(hit.fractionLeftSolid));
			auto surface = level.Surface(hit.material);
			Put(trace, TraceSurfaceName, surface.name);
			Put(trace, TraceSurfaceProps, surface.props);
			Put(trace, TraceSurfaceFlags, surface.flags);
			PutTrace(trace, start + DoubleAt(ray, RayStartOffset), delta, hit.distance);
		}

		/// The map's solid instances, where nearer, each traced in its own coordinates through vphysics as the engine traces
		/// static props
		void TraceInstances(const level::Level& level, const std::byte* ray, int mask, std::byte* trace, const math::Vector3d& start,
			const math::Vector3d& delta, const partition::Bounds& swept)
		{
			if (!(mask & ContentsSolid))
				return;
			auto shapes = vphysics::LevelInstanceShapes();
			if (!shapes)
				return;
			auto startPos = start + DoubleAt(ray, RayStartOffset);
			level.ForEachTileTouching(swept, [&](const gmxmap::Tile& tile) {
				for (std::uint32_t i = 0; i < tile.instanceCount && !Get<bool>(trace, TraceAllSolid); ++i)
				{
					const auto& instance = level.instances[tile.instanceFirst + i];
					const auto* collide = (instance.flags & gmxmap::InstanceSolid) ? shapes->Collide(instance.model) : nullptr;
					if (!collide)
						continue;
					math::Vector3d origin{instance.origin[0], instance.origin[1], instance.origin[2]};
					auto radius = level::InstanceRadius(level, instance);
					if (origin.x + radius < swept.min.x || origin.y + radius < swept.min.y || origin.z + radius < swept.min.z ||
						origin.x - radius > swept.max.x || origin.y - radius > swept.max.y || origin.z - radius > swept.max.z)
						continue;
					alignas(16) std::byte local[RaySize];
					RayFrom(ray, start - origin, delta, local);
					alignas(16) std::byte hit[BspInsertTraceSize]{};
					Put(hit, TraceFraction, 1.0f);
					vphysics::TraceCollide(local, collide, level::InstanceAngles(instance), hit);
					bool startSolid = Get<bool>(hit, TraceStartSolid);
					bool allSolid = Get<bool>(hit, TraceAllSolid);
					if (startSolid)
						Put(trace, TraceStartSolid, true);
					if (allSolid)
						Put(trace, TraceAllSolid, true);
					if (Get<float>(hit, TraceFraction) >= Get<float>(trace, TraceFraction) && !allSolid)
						continue;
					auto normal = DoubleAt(hit, TraceNormal);
					Put(trace, TraceNormal, mirror::Narrow(normal));
					Put(trace, TraceDistance, Get<float>(hit, TraceDistance));
					PutPlaneKind(trace, normal);
					Put(trace, TraceFraction, Get<float>(hit, TraceFraction));
					Put(trace, TraceContents, ContentsSolid);
					Put(trace, TraceFractionLeftSolid, Get<float>(hit, TraceFractionLeftSolid));
					Put(trace, TraceSurfaceName, static_cast<const char*>("**studio**"));
					Put(trace, TraceSurfaceProps, static_cast<std::int16_t>(shapes->Surface(instance.model)));
					Put(trace, TraceSurfaceFlags, std::uint16_t{0});
					PutTrace(trace, startPos, delta, math::Dot(normal, origin));
				}
			});
		}

		void BoxTraceHook(const std::byte* ray, int headNode, int mask, bool computeEndpoint, std::byte* trace)
		{
			auto& state = Current();
			auto level = headNode == 0 ? level::CurrentLevel() : nullptr;
			if (level)
			{
				// the stub's own brush is out of the way: the world is the GMX map's
				math::Vector3d start, delta;
				auto swept = SweptBox(ray, start, delta);
				state.clearTrace(trace);
				PutTrace(trace, start + DoubleAt(ray, RayStartOffset), delta, 0.0);
				TraceLevel(*level, ray, mask, trace, start, delta);
				TraceInstances(*level, ray, mask, trace, start, delta, swept);
				if (skyOnMiss > 0 && Get<float>(trace, TraceFraction) >= 1.0f && !Get<bool>(trace, TraceStartSolid))
					Put(trace, TraceSurfaceFlags, SurfSky);
				return;
			}
			if (state.client && !FrameOrigin())
			{
				std::shared_lock lock(DisplacementLock());
				return state.originalBoxTrace(ray, headNode, mask, computeEndpoint, trace);
			}
			auto world = headNode == 0 ? world::CurrentWorld() : nullptr;
			if (world)
				OpenBspInsertShell(*world);
			math::Vector3d start, delta;
			auto swept = SweptBox(ray, start, delta);
			{
				// the map's displacements, never a BSP-insert's
				std::shared_lock lock(DisplacementLock());
				TraceBsp(ray, headNode, mask, computeEndpoint, trace, start, delta, swept);
			}
			if (world)
				TraceBspInserts(ray, mask, trace, start, delta, swept);
		}
	}

	namespace
	{
		int BspContents(const float* point, int headNode, const math::Vector3d& at)
		{
			auto& state = Current();
			auto map = MapBounds();
			partition::Bounds here{at, at};
			if (map && headNode == 0 && !partition::Overlaps(here, *map) && !partition::Overlaps(here, StockWorld))
				return 0;
			// a GMX world's own BSP is a stub, its sealing sky walls and all
			if (world::CurrentWorld() && headNode == 0)
				return 0;
			if (!MovedFrame())
				return state.originalPointContents(point, headNode);
			auto absolute = mirror::Narrow(at);
			float where[3] = {absolute.x, absolute.y, absolute.z};
			QueryFrame world(math::Vector3d{});
			return state.originalPointContents(where, headNode);
		}

		int PointContentsHook(const float* point, int headNode)
		{
			auto& state = Current();
			if (auto level = headNode == 0 ? level::CurrentLevel() : nullptr)
				return static_cast<int>(level::PointContents(*level, DoublePoint(point)));
			if (state.client && !FrameOrigin())
				return state.originalPointContents(point, headNode);
			auto world = headNode == 0 ? world::CurrentWorld() : nullptr;
			if (world)
				OpenBspInsertShell(*world);
			auto at = DoublePoint(point);
			int contents = BspContents(point, headNode, at);
			if (auto chunks = world ? LoadedChunks() : nullptr)
			{
				chunks->ForEachPieceTouching({at, at}, [&](const auto& piece) {
					if (const auto* bspInsert = dynamic_cast<const BspInsertPiece*>(&piece))
						contents |= bspInsert->Collision().Contents(mirror::Narrow(gmx::world::QuarterTurned(at - bspInsert->Origin(), -bspInsert->QuarterTurns())));
				});
			}
			return contents;
		}

		std::expected<std::uintptr_t, std::string> CallAfter(std::uintptr_t function, const char* pattern, std::size_t call,
			const char* target, const char* what)
		{
			auto callSignature = Signature::Parse(pattern);
			auto targetSignature = Signature::Parse(target);
			if (!callSignature || !targetSignature)
				return std::unexpected(std::format("{}: signatures don't parse", what));
			auto at = callSignature->FindUnique({reinterpret_cast<const std::byte*>(function), 0x200});
			if (!at)
				return std::unexpected(std::format("{}: {}", what, at.error()));
			auto found = CallTarget(function + *at + call);
			if (!found)
				return std::unexpected(found.error());
			if (!targetSignature->MatchesStartOf({reinterpret_cast<const std::byte*>(*found), 0x100}))
				return std::unexpected(std::format("{} doesn't look as expected", what));
			return *found;
		}
	}

	void SetCollideableMover(CollideableToOriginFn toOrigin, CollideableBackFn back)
	{
		auto& state = Current();
		state.back = back;
		state.toOrigin = toOrigin;
	}

	SkyOnMiss::SkyOnMiss()
	{
		++skyOnMiss;
	}

	SkyOnMiss::~SkyOnMiss()
	{
		--skyOnMiss;
	}

	std::expected<TraceSites, std::string> TraceSites::Locate(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CEngineTraceServer");
		if (!vtable)
			return std::unexpected(vtable.error());

		auto function = (*vtable)[ClipRayToCollideableSlot];
		auto signature = Signature::Parse(ClipPattern);
		if (!signature)
			return std::unexpected(signature.error());
		if (!signature->MatchesStartOf({reinterpret_cast<const std::byte*>(function), 0x100}))
			return std::unexpected("CEngineTraceServer::ClipRayToCollideable doesn't look as expected");
		auto clearTrace = CallTarget(function + ClearTraceCall);
		if (!clearTrace)
			return std::unexpected(clearTrace.error());

		auto traceRay = (*vtable)[TraceRaySlot];
		auto callSignature = Signature::Parse(WorldTraceCallPattern);
		auto boxSignature = Signature::Parse(BoxTracePattern);
		if (!callSignature || !boxSignature)
			return std::unexpected("trace signatures don't parse");
		auto at = callSignature->FindUnique({reinterpret_cast<const std::byte*>(traceRay), 0x200});
		if (!at)
			return std::unexpected(std::format("TraceRay's world trace: {}", at.error()));
		auto boxTrace = CallTarget(traceRay + *at + WorldTraceCall);
		if (!boxTrace)
			return std::unexpected(boxTrace.error());
		if (!boxSignature->MatchesStartOf({reinterpret_cast<const std::byte*>(*boxTrace), 0x100}))
			return std::unexpected("CM_BoxTrace doesn't look as expected");

		auto pointContents = CallAfter((*vtable)[GetPointContentsSlot], WorldContentsCallPattern, WorldContentsCall,
			PointContentsPattern, "CM_PointContents");
		if (!pointContents)
			return std::unexpected(pointContents.error());

		return TraceSites{.clipRayToCollideable = function, .boxTrace = *boxTrace, .clearTrace = *clearTrace,
			.pointContents = *pointContents};
	}

	std::expected<void, std::string> TracePatch::Apply(const ModuleImage& image)
	{
		auto sites = TraceSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto arrays = CollisionArrays::Locate(sites->pointContents);
		if (!arrays)
			return std::unexpected(arrays.error());
		SetCollisionArrays(*arrays);
		if (auto collision = CollisionBinary::Locate(image, sites->boxTrace, sites->pointContents); !collision)
			Log::Warning("inserts: no collision: {}", collision.error());
		else if (auto installed = InstallBspInsertCollision(*collision); !installed)
			Log::Warning("inserts: no collision: {}", installed.error());

		auto& state = Current();
		state.clearTrace = reinterpret_cast<ClearTraceFn>(sites->clearTrace);
		state.client = client_;
		for (auto [target, hook, original] : {
				 std::tuple{sites->clipRayToCollideable, reinterpret_cast<void*>(&ClipHook), reinterpret_cast<void**>(&state.original)},
				 std::tuple{sites->boxTrace, reinterpret_cast<void*>(&BoxTraceHook), reinterpret_cast<void**>(&state.originalBoxTrace)},
				 std::tuple{sites->pointContents, reinterpret_cast<void*>(&PointContentsHook),
					 reinterpret_cast<void**>(&state.originalPointContents)},
			 })
		{
			// the client's entities are already in its frame
			if (client_ && target == sites->clipRayToCollideable)
				continue;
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
