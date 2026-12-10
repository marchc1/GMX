#include "gmx/engine/partition_patch.h"

#include "gmx/activation.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/map_bounds.h"
#include "gmx/engine/partition_binary.h"
#include "gmx/engine/partition_binary_sites.h"
#include "gmx/engine/trace_sites.h"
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

		using InitFn = void (*)(void* self, const float* worldMin, const float* worldMax);
		using CallbackFn = void (*)(void* self, void* callback);

		struct QueryCallback
		{
			void* callback = nullptr;
			bool old = false;
		};

		/// The game's numbers the hooks use (partition_binary_sites.h, trace_sites.h), for this build
		struct Layout
		{
			/// IPartitionQueryCallback: OnPreQuery_V1, OnPreQuery, OnPostQuery, in bytes
			std::ptrdiff_t onPreQueryV1Slot = 0;
			std::ptrdiff_t onPreQuerySlot = 0;
			std::ptrdiff_t onPostQuerySlot = 0;
			/// Ray_t starts with m_Start then m_Delta, both VectorAligned
			std::ptrdiff_t rayStart = 0;
			std::ptrdiff_t rayDelta = 0;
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
			take(sites::OnPreQueryV1Slot, layout.onPreQueryV1Slot);
			take(sites::OnPreQuerySlot, layout.onPreQuerySlot);
			take(sites::OnPostQuerySlot, layout.onPostQuerySlot);
			take(sites::RayStart, layout.rayStart);
			take(sites::RayDelta, layout.rayDelta);
			if (!missing.empty())
				return std::unexpected(missing);
			return layout;
		}

		struct State
		{
			PartitionBinary binary;
			Layout layout;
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
			std::atomic<PartitionInitialized> initialized = nullptr;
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

		/// The game's own client lists hold its client's entities, whose floats are relative to the client's frame as
		/// they are in the stock partition: taken as they are, with no doubles behind them
		bool ClientLists(ListMask lists)
		{
			return (lists & Current().binary.clientLists) != 0;
		}

		math::Vector3d QueryPoint(ListMask lists, const float* v)
		{
			return ClientLists(lists) ? VectorOf(v) : DoublePoint(v);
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
						VirtualAt<void (*)(void*)>(callback, state.layout.onPreQueryV1Slot)(callback);
					else
						VirtualAt<void (*)(void*, int)>(callback, state.layout.onPreQuerySlot)(callback, static_cast<int>(lists));
				}
			}

			~QueryScope()
			{
				auto& state = Current();
				for (const auto& [callback, old] : state.callbacks)
				{
					if (!old)
						VirtualAt<void (*)(void*, int)>(callback, state.layout.onPostQuerySlot)(callback, static_cast<int>(lists_));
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
			auto found = search && ThreadFrame() ? Current().found.load() : nullptr;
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
			auto mask = static_cast<ListMask>(lists);
			Grid().AddLists(handle, mask);
			Grid().Place(handle, ClientLists(mask) ? BoundsOf(mins, maxs) : ElementBounds(entity, mins, maxs));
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
			Grid().QueryBox(mask, {QueryPoint(mask, mins), QueryPoint(mask, maxs)}, matches.List());
			Enumerate(matches.List(), enumerator, true);
		}

		void EnumerateInSphere(void*, int lists, const float* origin, float radius, bool, void* enumerator)
		{
			// the stock sphere query is its bounding box too
			auto mask = static_cast<ListMask>(lists);
			QueryScope scope(mask);
			Matches matches;
			auto center = QueryPoint(mask, origin);
			math::Vector3d reach{radius, radius, radius};
			Grid().QueryBox(mask, {center - reach, center + reach}, matches.List());
			Enumerate(matches.List(), enumerator, true);
		}

		void EnumerateAlongRay(void*, int lists, const std::byte* ray, bool, void* enumerator)
		{
			const auto& binary = Current().binary;
			const auto& layout = Current().layout;
			auto mask = static_cast<ListMask>(lists);
			QueryScope scope(mask);
			Matches matches;

			auto doubles = ClientLists(mask) ? std::nullopt
											 : DoubleRay(reinterpret_cast<const float*>(ray + layout.rayStart),
												 reinterpret_cast<const float*>(ray + layout.rayDelta));
			auto start = doubles ? doubles->start : VectorAt(ray, layout.rayStart);
			auto delta = doubles ? doubles->delta : VectorAt(ray, layout.rayDelta);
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
			Grid().QueryPoint(mask, QueryPoint(mask, point), matches.List());
			Enumerate(matches.List(), enumerator, true);
		}

		/// Hooked with GMX off too: the game's client view goes by it on any server
		void Init(void* self, const float* worldMin, const float* worldMax)
		{
			auto& state = Current();
			state.originalInit(self, worldMin, worldMax);
			// the stock Init drops every handle, so this does too
			if (GmxActive())
			{
				Grid().Clear();
				SetMapBounds(BoundsOf(worldMin, worldMax));
			}
			if (auto initialized = state.initialized.load())
				initialized(worldMin, worldMax);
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
		auto layout = ResolveLayout();
		if (!layout)
			return std::unexpected(layout.error());

		auto& state = Current();
		state.binary = *binary;
		state.layout = *layout;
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
				 Hook(a, b.init, &Init, &state.originalInit),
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

	void OnPartitionInit(PartitionInitialized initialized)
	{
		Current().initialized = initialized;
	}

	void SetFoundInFrame(FoundInFrame found)
	{
		Current().found = found;
	}

	void SetElementBoundsProvider(ElementBoundsProvider provider)
	{
		Current().provider = provider;
	}
}
