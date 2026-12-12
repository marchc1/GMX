#include "gmx/engine/trace_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/engine/map_bounds.h"
#include "gmx/engine/partition_patch.h"
#include "gmx/engine/trace_sites.h"
#include "gmx/hooking/detour.h"
#include "gmx/level/level_trace.h"
#include "gmx/vphysics/level_physics.h"
#include "gmx/mirror/mirror.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <tuple>
#include <unordered_set>
#include <vector>

namespace gmx::engine
{
	namespace
	{
		/// Ray_t and what CM_BoxTrace fills of a trace_t: buffers for them are this big
		constexpr std::size_t RaySize = 0x50;
		constexpr std::size_t TraceSize = 0x68;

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

		/// Ray_t's and trace_t's fields (trace_sites.h), for this build
		struct Layout
		{
			std::ptrdiff_t rayStart = 0;
			std::ptrdiff_t rayDelta = 0;
			std::ptrdiff_t rayStartOffset = 0;
			std::ptrdiff_t rayExtents = 0;
			std::ptrdiff_t rayIsSwept = 0;
			std::ptrdiff_t traceStart = 0;
			std::ptrdiff_t traceEnd = 0;
			std::ptrdiff_t traceNormal = 0;
			std::ptrdiff_t traceDistance = 0;
			std::ptrdiff_t tracePlaneType = 0;
			std::ptrdiff_t tracePlaneSigns = 0;
			std::ptrdiff_t traceFraction = 0;
			std::ptrdiff_t traceContents = 0;
			std::ptrdiff_t traceAllSolid = 0;
			std::ptrdiff_t traceStartSolid = 0;
			std::ptrdiff_t traceFractionLeftSolid = 0;
			std::ptrdiff_t traceSurfaceName = 0;
			std::ptrdiff_t traceSurfaceProps = 0;
			std::ptrdiff_t traceSurfaceFlags = 0;
		};

		std::expected<Layout, std::string> ResolveLayout()
		{
			Layout layout;
			std::string missing;
			auto take = [&missing](const auto& value, auto& into) {
				if (auto got = value.Get())
					into = *got;
				else if (missing.empty())
					missing = got.error();
			};
			take(sites::RayStart, layout.rayStart);
			take(sites::RayDelta, layout.rayDelta);
			take(sites::RayStartOffset, layout.rayStartOffset);
			take(sites::RayExtents, layout.rayExtents);
			take(sites::RayIsSwept, layout.rayIsSwept);
			take(sites::TraceStart, layout.traceStart);
			take(sites::TraceEnd, layout.traceEnd);
			take(sites::TraceNormal, layout.traceNormal);
			take(sites::TraceDistance, layout.traceDistance);
			take(sites::TracePlaneType, layout.tracePlaneType);
			take(sites::TracePlaneSigns, layout.tracePlaneSigns);
			take(sites::TraceFraction, layout.traceFraction);
			take(sites::TraceContents, layout.traceContents);
			take(sites::TraceAllSolid, layout.traceAllSolid);
			take(sites::TraceStartSolid, layout.traceStartSolid);
			take(sites::TraceFractionLeftSolid, layout.traceFractionLeftSolid);
			take(sites::TraceSurfaceName, layout.traceSurfaceName);
			take(sites::TraceSurfaceProps, layout.traceSurfaceProps);
			take(sites::TraceSurfaceFlags, layout.traceSurfaceFlags);
			if (!missing.empty())
				return std::unexpected(missing);
			return layout;
		}

		struct State
		{
			Layout layout;
			std::vector<Detour> detours;
			ClipFn original = nullptr;
			BoxTraceFn originalBoxTrace = nullptr;
			ClearTraceFn clearTrace = nullptr;
			PointContentsFn originalPointContents = nullptr;
			TraceRole role = TraceRole::Server;
			std::atomic<CollideableToOriginFn> toOrigin = nullptr;
			std::atomic<CollideableBackFn> back = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		const Layout& Offsets()
		{
			return Current().layout;
		}

		/// The client's traces: its world part is stock unless the client has a frame, its entities are in its frame
		bool ClientSide()
		{
			auto role = Current().role;
			return role == TraceRole::Client || (role == TraceRole::Both && !InServerScope());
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
			auto fraction = Get<float>(trace, Offsets().traceFraction);
			Put(trace, Offsets().traceStart, mirror::Narrow(startPos - frame));
			Put(trace, Offsets().traceEnd, mirror::Narrow(startPos + delta * static_cast<double>(fraction) - frame));
			auto normal = DoubleAt(trace, Offsets().traceNormal);
			auto distance = Get<float>(trace, Offsets().traceDistance) + distanceShift - math::Dot(normal, frame);
			Put(trace, Offsets().traceDistance, static_cast<float>(distance));
		}

		/// A copy of the ray, starting at start
		void RayFrom(const std::byte* ray, const math::Vector3d& start, const math::Vector3d& delta, std::byte* copy)
		{
			std::memcpy(copy, ray, RaySize);
			Put(copy, Offsets().rayStart, mirror::Narrow(start));
			Put(copy, Offsets().rayDelta, mirror::Narrow(delta));
			Put(copy, Offsets().rayIsSwept, math::LengthSqr(delta) != 0.0);
		}

		void ClipHook(void* self, const std::byte* ray, unsigned mask, void* collideable, std::byte* trace)
		{
			auto& state = Current();
			if (ClientSide())
				return state.original(self, ray, mask, collideable, trace);
			const auto& layout = Offsets();
			auto doubles = DoubleRay(reinterpret_cast<const float*>(ray + layout.rayStart), reinterpret_cast<const float*>(ray + layout.rayDelta));
			auto start = doubles ? doubles->start : DoubleAt(ray, layout.rayStart);
			auto delta = doubles ? doubles->delta : DoubleAt(ray, layout.rayDelta);
			auto startPos = start + DoubleAt(ray, layout.rayStartOffset);
			alignas(16) std::byte moved[RaySize];

			auto toOrigin = state.toOrigin.load();
			math::Vector3d origin;
			bool hitboxes = false;
			if (!toOrigin || !collideable || !toOrigin(collideable, &origin, &hitboxes))
			{
				if (!ThreadFrame())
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
			PutTrace(trace, startPos, delta, math::Dot(DoubleAt(trace, layout.traceNormal), origin));
		}

		/// The ray's whole swept box, in double where its caller has the doubles
		partition::Bounds SweptBox(const std::byte* ray, math::Vector3d& start, math::Vector3d& delta)
		{
			const auto& layout = Offsets();
			auto doubles = DoubleRay(reinterpret_cast<const float*>(ray + layout.rayStart), reinterpret_cast<const float*>(ray + layout.rayDelta));
			start = doubles ? doubles->start : DoubleAt(ray, layout.rayStart);
			delta = doubles ? doubles->delta : DoubleAt(ray, layout.rayDelta);
			auto extents = DoubleAt(ray, layout.rayExtents);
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
			auto startPos = start + DoubleAt(ray, Offsets().rayStartOffset);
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
			Put(trace, Offsets().tracePlaneType, type);
			Put(trace, Offsets().tracePlaneSigns, signs);
		}

		/// The GMX map's world, where it's nearer than what's found so far
		void TraceLevel(const level::Level& level, const std::byte* ray, int mask, std::byte* trace, const math::Vector3d& start,
			const math::Vector3d& delta)
		{
			auto hit = level::Trace(level, start, delta, DoubleAt(ray, Offsets().rayExtents), static_cast<std::uint32_t>(mask));
			if (hit.startSolid)
				Put(trace, Offsets().traceStartSolid, true);
			if (hit.allSolid)
				Put(trace, Offsets().traceAllSolid, true);
			if (hit.fraction >= Get<float>(trace, Offsets().traceFraction) && !hit.allSolid)
			{
				if (hit.startSolid)
					Put(trace, Offsets().traceContents, static_cast<int>(hit.contents));
				return;
			}
			Put(trace, Offsets().traceNormal, mirror::Narrow(hit.normal));
			Put(trace, Offsets().traceDistance, 0.0f);
			PutPlaneKind(trace, hit.normal);
			Put(trace, Offsets().traceFraction, static_cast<float>(hit.fraction));
			Put(trace, Offsets().traceContents, static_cast<int>(hit.contents));
			Put(trace, Offsets().traceFractionLeftSolid, static_cast<float>(hit.fractionLeftSolid));
			auto surface = level.Surface(hit.material);
			Put(trace, Offsets().traceSurfaceName, surface.name);
			Put(trace, Offsets().traceSurfaceProps, surface.props);
			Put(trace, Offsets().traceSurfaceFlags, surface.flags);
			PutTrace(trace, start + DoubleAt(ray, Offsets().rayStartOffset), delta, hit.distance);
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
			auto startPos = start + DoubleAt(ray, Offsets().rayStartOffset);
			auto extents = DoubleAt(ray, Offsets().rayExtents);
			double enter = 0.0, leave = 0.0;
			if (!level::SweepWithin(level, start, delta, extents, enter, leave))
				return;
			// a tile's worth of the sweep at a time, as level::Trace walks it: a long sweep's box holds most of the map
			int pieces = level::PiecesOf(level, delta, enter, leave, extents);
			double reach = math::Length(extents);
			double lengthSquared = math::Dot(delta, delta);
			std::unordered_set<const gmxmap::Tile*> seen;
			auto traceTile = [&](const gmxmap::Tile& tile) {
				if (!seen.insert(&tile).second)
					return;
				for (std::uint32_t i = 0; i < tile.instanceCount && !Get<bool>(trace, Offsets().traceAllSolid); ++i)
				{
					const auto& instance = level.instances[tile.instanceFirst + i];
					const auto* collide = (instance.flags & gmxmap::InstanceSolid) ? shapes->Collide(instance.model) : nullptr;
					if (!collide)
						continue;
					math::Vector3d origin{instance.origin[0], instance.origin[1], instance.origin[2]};
					auto radius = level::InstanceRadius(level, instance);
					// its sphere against the whole sweep: a tile is only looked at once
					double along = lengthSquared > 0.0 ? std::clamp(math::Dot(origin - start, delta) / lengthSquared, 0.0, 1.0) : 0.0;
					auto nearest = start + delta * along - origin;
					if (math::Dot(nearest, nearest) > (radius + reach) * (radius + reach))
						continue;
					alignas(16) std::byte local[RaySize];
					RayFrom(ray, start - origin, delta, local);
					alignas(16) std::byte hit[TraceSize]{};
					Put(hit, Offsets().traceFraction, 1.0f);
					vphysics::TraceCollide(local, collide, level::InstanceAngles(instance), hit);
					bool startSolid = Get<bool>(hit, Offsets().traceStartSolid);
					bool allSolid = Get<bool>(hit, Offsets().traceAllSolid);
					if (startSolid)
						Put(trace, Offsets().traceStartSolid, true);
					if (allSolid)
						Put(trace, Offsets().traceAllSolid, true);
					if (Get<float>(hit, Offsets().traceFraction) >= Get<float>(trace, Offsets().traceFraction) && !allSolid)
						continue;
					auto normal = DoubleAt(hit, Offsets().traceNormal);
					Put(trace, Offsets().traceNormal, mirror::Narrow(normal));
					Put(trace, Offsets().traceDistance, Get<float>(hit, Offsets().traceDistance));
					PutPlaneKind(trace, normal);
					Put(trace, Offsets().traceFraction, Get<float>(hit, Offsets().traceFraction));
					Put(trace, Offsets().traceContents, ContentsSolid);
					Put(trace, Offsets().traceFractionLeftSolid, Get<float>(hit, Offsets().traceFractionLeftSolid));
					Put(trace, Offsets().traceSurfaceName, static_cast<const char*>("**studio**"));
					Put(trace, Offsets().traceSurfaceProps, static_cast<std::int16_t>(shapes->Surface(instance.model)));
					Put(trace, Offsets().traceSurfaceFlags, std::uint16_t{0});
					PutTrace(trace, startPos, delta, math::Dot(normal, origin));
				}
			};
			for (int k = 0; k < pieces && !Get<bool>(trace, Offsets().traceAllSolid); ++k)
			{
				double from = enter + (leave - enter) * k / pieces, to = enter + (leave - enter) * (k + 1) / pieces;
				// what's nearer than this piece is found already
				if (Get<float>(trace, Offsets().traceFraction) < from)
					break;
				auto a = start + delta * from, b = start + delta * to;
				partition::Bounds region;
				for (std::size_t axis = 0; axis < 3; ++axis)
				{
					region.min[axis] = std::max(std::min(a[axis], b[axis]) - extents[axis] - 1.0, swept.min[axis]);
					region.max[axis] = std::min(std::max(a[axis], b[axis]) + extents[axis] + 1.0, swept.max[axis]);
				}
				level.ForEachTileTouching(region, [&](const gmxmap::Tile& tile) { traceTile(tile); });
			}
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
				PutTrace(trace, start + DoubleAt(ray, Offsets().rayStartOffset), delta, 0.0);
				TraceLevel(*level, ray, mask, trace, start, delta);
				TraceInstances(*level, ray, mask, trace, start, delta, swept);
				if (skyOnMiss > 0 && Get<float>(trace, Offsets().traceFraction) >= 1.0f && !Get<bool>(trace, Offsets().traceStartSolid))
					Put(trace, Offsets().traceSurfaceFlags, SurfSky);
				return;
			}
			if (ClientSide() && !FrameOrigin())
				return state.originalBoxTrace(ray, headNode, mask, computeEndpoint, trace);
			math::Vector3d start, delta;
			auto swept = SweptBox(ray, start, delta);
			TraceBsp(ray, headNode, mask, computeEndpoint, trace, start, delta, swept);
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
			if (ClientSide() && !FrameOrigin())
				return state.originalPointContents(point, headNode);
			return BspContents(point, headNode, DoublePoint(point));
		}

		/// What the call in function's first bytes goes to, checked to be target
		std::expected<std::uintptr_t, std::string> CallAfter(const ModuleImage& image, const Site& function, const Site& call,
			std::string_view capture, const Site& target)
		{
			auto found = function.Resolve(image);
			if (!found)
				return std::unexpected(found.error());
			auto at = call.ResolveIn({reinterpret_cast<const std::byte*>(found->Address()), 0x200});
			if (!at)
				return std::unexpected(at.error());
			auto called = at->Capture<std::uintptr_t>(capture);
			if (!called)
				return std::unexpected(called.error());
			auto checked = target.ResolveAt(*called);
			if (!checked)
				return std::unexpected(checked.error());
			return checked->Address();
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
		auto clip = sites::ClipRayToCollideable.Resolve(image);
		if (!clip)
			return std::unexpected(clip.error());
		auto clearTrace = clip->Capture<std::uintptr_t>("clearTrace");
		if (!clearTrace)
			return std::unexpected(clearTrace.error());

		auto boxTrace = CallAfter(image, sites::TraceRay, sites::TraceRayWorldCall, "boxTrace", sites::BoxTrace);
		if (!boxTrace)
			return std::unexpected(boxTrace.error());

		auto pointContents = CallAfter(image, sites::GetPointContents, sites::GetPointContentsWorldCall, "pointContents",
			sites::PointContents);
		if (!pointContents)
			return std::unexpected(pointContents.error());

		return TraceSites{.clipRayToCollideable = clip->Address(), .boxTrace = *boxTrace, .clearTrace = *clearTrace,
			.pointContents = *pointContents};
	}

	std::expected<void, std::string> TracePatch::Apply(const ModuleImage& image)
	{
		auto found = TraceSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto layout = ResolveLayout();
		if (!layout)
			return std::unexpected(layout.error());

		auto& state = Current();
		state.layout = *layout;
		state.clearTrace = reinterpret_cast<ClearTraceFn>(found->clearTrace);
		state.role = role_;
		for (auto [target, hook, original] : {
				 std::tuple{found->clipRayToCollideable, reinterpret_cast<void*>(&ClipHook), reinterpret_cast<void**>(&state.original)},
				 std::tuple{found->boxTrace, reinterpret_cast<void*>(&BoxTraceHook), reinterpret_cast<void**>(&state.originalBoxTrace)},
				 std::tuple{found->pointContents, reinterpret_cast<void*>(&PointContentsHook),
					 reinterpret_cast<void**>(&state.originalPointContents)},
			 })
		{
			// the client's entities are already in its frame
			if (role_ == TraceRole::Client && target == found->clipRayToCollideable)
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
