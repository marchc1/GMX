#include "gmx/engine/partition_patch.h"

#include "gmx/activation.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/map_bounds.h"
#include "gmx/engine/partition_binary.h"
#include "gmx/hooking/detour.h"
#include "gmx/partition/spatial_grid.h"

#include <atomic>
#include <optional>
#include <vector>

namespace gmx::engine
{
	namespace
	{
		using partition::Handle;
		using partition::ListMask;

		// IPartitionEnumerator::EnumElement
		constexpr int IterationStop = 1;
		using EnumElementFn = int (*)(void* enumerator, void* handleEntity);

		// IPartitionQueryCallback: OnPreQuery_V1, OnPreQuery, OnPostQuery
		constexpr std::ptrdiff_t OnPreQueryV1Slot = 0x0;
		constexpr std::ptrdiff_t OnPreQuerySlot = 0x8;
		constexpr std::ptrdiff_t OnPostQuerySlot = 0x10;

		// Ray_t starts with m_Start then m_Delta, both VectorAligned
		constexpr std::ptrdiff_t RayStart = 0x0;
		constexpr std::ptrdiff_t RayDelta = 0x10;

		using InitFn = void (*)(void* self, const float* worldMin, const float* worldMax);
		using CallbackFn = void (*)(void* self, void* callback);

		struct QueryCallback
		{
			void* callback = nullptr;
			bool old = false;
		};

		struct State
		{
			PartitionBinary binary;
			std::optional<partition::SpatialGrid> grid;
			// not locked, like the stock list: only changed while the game's threads are joined
			std::vector<QueryCallback> callbacks;
			std::vector<Detour> detours;
			/// The query callbacks' hooks, on with GMX off too: the game installs some once, not per level
			std::vector<Detour> always;
			InitFn originalInit = nullptr;
			CallbackFn originalInstallV1 = nullptr;
			CallbackFn originalInstall = nullptr;
			CallbackFn originalRemove = nullptr;
			std::atomic<ElementBoundsProvider> provider = nullptr;
			std::atomic<FoundInFrame> found = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		partition::SpatialGrid& Grid()
		{
			return *Current().grid;
		}

		template <class Fn>
		Fn VirtualAt(void* object, std::ptrdiff_t offset)
		{
			auto vtable = *static_cast<const std::byte* const*>(object);
			return *reinterpret_cast<const Fn*>(vtable + offset);
		}

		math::Vector3d VectorOf(const float* v)
		{
			return {v[0], v[1], v[2]};
		}

		math::Vector3d VectorAt(const std::byte* base, std::ptrdiff_t offset)
		{
			return VectorOf(reinterpret_cast<const float*>(base + offset));
		}

		partition::Bounds BoundsOf(const float* mins, const float* maxs)
		{
			return {VectorOf(mins), VectorOf(maxs)};
		}

		/// What the stock queries do around the search: the MDL cache lock, then the query callbacks
		class QueryScope
		{
		public:
			explicit QueryScope(ListMask lists)
				: lists_(lists)
			{
				auto& state = Current();
				cache_ = *reinterpret_cast<void* const*>(state.binary.mdlCacheGlobal);
				if (cache_)
					VirtualAt<void (*)(void*)>(cache_, state.binary.mdlBeginLockSlot)(cache_);

				for (const auto& [callback, old] : state.callbacks)
				{
					if (old)
						VirtualAt<void (*)(void*)>(callback, OnPreQueryV1Slot)(callback);
					else
						VirtualAt<void (*)(void*, int)>(callback, OnPreQuerySlot)(callback, static_cast<int>(lists));
				}
			}

			~QueryScope()
			{
				auto& state = Current();
				for (const auto& [callback, old] : state.callbacks)
				{
					if (!old)
						VirtualAt<void (*)(void*, int)>(callback, OnPostQuerySlot)(callback, static_cast<int>(lists_));
				}

				if (cache_)
					VirtualAt<void (*)(void*)>(cache_, state.binary.mdlEndLockSlot)(cache_);
			}

			QueryScope(const QueryScope&) = delete;
			QueryScope& operator=(const QueryScope&) = delete;

		private:
			ListMask lists_;
			void* cache_ = nullptr;
		};

		/// One match list per nesting level: enumerators run queries of their own
		class Matches
		{
		public:
			Matches()
			{
				if (depth_ >= pool_.size())
					pool_.emplace_back();
				list_ = &pool_[depth_++];
				list_->clear();
			}

			~Matches() { --depth_; }

			Matches(const Matches&) = delete;
			Matches& operator=(const Matches&) = delete;

			std::vector<partition::Match>& List() { return *list_; }

		private:
			static thread_local std::vector<std::vector<partition::Match>> pool_;
			static thread_local std::size_t depth_;
			std::vector<partition::Match>* list_ = nullptr;
		};

		thread_local std::vector<std::vector<partition::Match>> Matches::pool_;
		thread_local std::size_t Matches::depth_ = 0;

		/// Enumerators can remove or hide what they're given, so each match is checked before it's passed on
		void Enumerate(const std::vector<partition::Match>& matches, void* enumerator, bool search = false)
		{
			auto enumElement = VirtualAt<EnumElementFn>(enumerator, 0);
			auto found = search && FrameOrigin() ? Current().found.load() : nullptr;
			for (const auto& match : matches)
			{
				if (!Grid().StillValid(match))
					continue;
				if (found)
					found(match.entity);
				if (enumElement(enumerator, match.entity) == IterationStop)
					return;
			}
		}

		partition::Bounds ElementBounds(void* entity, const float* mins, const float* maxs)
		{
			auto provider = Current().provider.load();
			auto bounds = (provider && entity) ? provider(entity, mins, maxs) : std::nullopt;
			return bounds ? *bounds : BoundsOf(mins, maxs);
		}

		Handle CreateHandleInserted(void*, void* entity, int lists, const float* mins, const float* maxs)
		{
			auto handle = Grid().Create(entity);
			if (handle == partition::InvalidHandle)
				return handle;
			Grid().AddLists(handle, static_cast<ListMask>(lists));
			Grid().Place(handle, ElementBounds(entity, mins, maxs));
			return handle;
		}

		Handle CreateHandle(void*, void* entity)
		{
			return Grid().Create(entity);
		}

		void DestroyHandle(void*, Handle handle)
		{
			Grid().Destroy(handle);
		}

		void Insert(void*, int lists, Handle handle)
		{
			Grid().AddLists(handle, static_cast<ListMask>(lists));
		}

		void RemoveAll(void*, Handle handle)
		{
			Grid().SetLists(handle, 0);
		}

		void Remove(void*, int lists, Handle handle)
		{
			Grid().RemoveLists(handle, static_cast<ListMask>(lists));
		}

		void RemoveAndInsert(void*, int removeLists, int insertLists, Handle handle)
		{
			Grid().RemoveLists(handle, static_cast<ListMask>(removeLists));
			Grid().AddLists(handle, static_cast<ListMask>(insertLists));
		}

		void ElementMoved(void*, Handle handle, const float* mins, const float* maxs)
		{
			Grid().Move(handle, ElementBounds(Grid().EntityOf(handle), mins, maxs));
		}

		int HideElement(void*, Handle handle)
		{
			Grid().SetHidden(handle, true);
			return 1;
		}

		void UnhideElement(void*, Handle handle, int)
		{
			Grid().SetHidden(handle, false);
		}

		// the stock list is kept as well, for while GMX is off
		void InstallQueryCallbackV1(void* self, void* callback)
		{
			Current().originalInstallV1(self, callback);
			if (callback)
				Current().callbacks.push_back({callback, true});
		}

		void InstallQueryCallback(void* self, void* callback)
		{
			Current().originalInstall(self, callback);
			if (callback)
				Current().callbacks.push_back({callback, false});
		}

		void RemoveQueryCallback(void* self, void* callback)
		{
			Current().originalRemove(self, callback);
			// the stock one moves the last callback into the gap
			auto& callbacks = Current().callbacks;
			for (auto i = callbacks.size(); i-- > 0;)
			{
				if (callbacks[i].callback == callback)
				{
					callbacks[i] = callbacks.back();
					callbacks.pop_back();
					return;
				}
			}
		}

		void EnumerateInBox(void*, int lists, const float* mins, const float* maxs, bool, void* enumerator)
		{
			auto mask = static_cast<ListMask>(lists);
			QueryScope scope(mask);
			Matches matches;
			Grid().QueryBox(mask, {DoublePoint(mins), DoublePoint(maxs)}, matches.List());
			Enumerate(matches.List(), enumerator, true);
		}

		void EnumerateInSphere(void*, int lists, const float* origin, float radius, bool, void* enumerator)
		{
			// the stock sphere query is its bounding box too
			auto mask = static_cast<ListMask>(lists);
			QueryScope scope(mask);
			Matches matches;
			auto center = DoublePoint(origin);
			math::Vector3d reach{radius, radius, radius};
			Grid().QueryBox(mask, {center - reach, center + reach}, matches.List());
			Enumerate(matches.List(), enumerator, true);
		}

		void EnumerateAlongRay(void*, int lists, const std::byte* ray, bool, void* enumerator)
		{
			const auto& binary = Current().binary;
			auto mask = static_cast<ListMask>(lists);
			QueryScope scope(mask);
			Matches matches;

			auto doubles = DoubleRay(reinterpret_cast<const float*>(ray + RayStart), reinterpret_cast<const float*>(ray + RayDelta));
			auto start = doubles ? doubles->start : VectorAt(ray, RayStart);
			auto delta = doubles ? doubles->delta : VectorAt(ray, RayDelta);
			auto extents = VectorAt(ray, binary.rayExtentsOffset);
			// a far ray can be shorter than a float step: the engine's Ray_t says it isn't swept
			bool swept = doubles ? math::LengthSqr(delta) != 0.0 : *reinterpret_cast<const bool*>(ray + binary.rayIsSweptOffset);
			if (swept)
				Grid().QuerySweep(mask, {start, delta, extents}, matches.List());
			else
				Grid().QueryBox(mask, {start - extents, start + extents}, matches.List());

			Enumerate(matches.List(), enumerator);
		}

		void EnumerateAtPoint(void*, int lists, const float* point, bool, void* enumerator)
		{
			auto mask = static_cast<ListMask>(lists);
			QueryScope scope(mask);
			Matches matches;
			Grid().QueryPoint(mask, DoublePoint(point), matches.List());
			Enumerate(matches.List(), enumerator, true);
		}

		void Init(void* self, const float* worldMin, const float* worldMax)
		{
			// the stock Init drops every handle, so this does too
			Current().originalInit(self, worldMin, worldMax);
			Grid().Clear();
			SetMapBounds(BoundsOf(worldMin, worldMax));
		}

		template <class Fn>
		std::expected<void, std::string> Hook(std::vector<Detour>& detours, std::uintptr_t target, Fn replacement, Fn* original = nullptr)
		{
			auto detour = Detour::Create(reinterpret_cast<void*>(target), reinterpret_cast<void*>(replacement));
			if (!detour)
				return std::unexpected(detour.error());
			if (original)
				*original = detour->Original<Fn>();
			detours.push_back(std::move(*detour));
			return {};
		}
	}

	std::expected<void, std::string> PartitionPatch::Apply(const ModuleImage& image)
	{
		auto binary = PartitionBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());

		auto& state = Current();
		state.binary = *binary;
		state.grid.emplace(binary->clientLists);

		const auto& b = *binary;
		auto& d = state.detours;
		auto& a = state.always;
		for (auto hooked : {
				 Hook(d, b.createHandleInserted, &CreateHandleInserted),
				 Hook(d, b.createHandle, &CreateHandle),
				 Hook(d, b.destroyHandle, &DestroyHandle),
				 Hook(d, b.insert, &Insert),
				 Hook(d, b.removeAll, &RemoveAll),
				 Hook(d, b.remove, &Remove),
				 Hook(d, b.removeAndInsert, &RemoveAndInsert),
				 Hook(d, b.elementMoved, &ElementMoved),
				 Hook(d, b.hideElement, &HideElement),
				 Hook(d, b.unhideElement, &UnhideElement),
				 Hook(a, b.installQueryCallbackV1, &InstallQueryCallbackV1, &state.originalInstallV1),
				 Hook(a, b.removeQueryCallback, &RemoveQueryCallback, &state.originalRemove),
				 Hook(d, b.enumerateInBox, &EnumerateInBox),
				 Hook(d, b.enumerateInSphere, &EnumerateInSphere),
				 Hook(d, b.enumerateAlongRay, &EnumerateAlongRay),
				 Hook(d, b.enumerateAtPoint, &EnumerateAtPoint),
				 Hook(a, b.installQueryCallback, &InstallQueryCallback, &state.originalInstall),
				 Hook(d, b.init, &Init, &state.originalInit),
			 })
		{
			if (!hooked)
			{
				state.detours.clear();
				state.always.clear();
				return hooked;
			}
		}

		for (auto& detour : state.detours)
		{
			if (auto enabled = detour.Enable(); !enabled)
			{
				state.detours.clear();
				state.always.clear();
				return enabled;
			}
		}
		for (auto& detour : state.always)
		{
			if (auto enabled = detour.EnableAlways(); !enabled)
			{
				state.detours.clear();
				state.always.clear();
				return enabled;
			}
		}
		// set again by the next level's Init with GMX on
		OnGmxSwitch([](bool) { ForgetMapBounds(); });
		return {};
	}

	void SetFoundInFrame(FoundInFrame found)
	{
		Current().found = found;
	}

	partition::ListMask ClientLists()
	{
		return Current().grid ? Current().binary.clientLists : 0;
	}

	double NearestElement(partition::ListMask lists, const float* at, double reach, ElementCounted counted)
	{
		auto& state = Current();
		if (!state.grid || !lists)
			return reach;
		// as the stock queries take their points
		auto point = DoublePoint(at);
		QueryScope scope(lists);
		Matches matches;
		math::Vector3d extent{reach, reach, reach};
		Grid().QueryBox(lists, {point - extent, point + extent}, matches.List());
		double nearest = reach;
		for (const auto& match : matches.List())
		{
			partition::Bounds bounds;
			if (!Grid().StillValid(match) || !Grid().BoundsOf(match.handle, bounds))
				continue;
			double distance = partition::DistanceTo(bounds, point);
			if (distance < nearest && (!counted || counted(match.entity, bounds, point)))
				nearest = distance;
		}
		return nearest;
	}

	void SetElementBoundsProvider(ElementBoundsProvider provider)
	{
		Current().provider = provider;
	}
}
