#include "gmx/server/collision_property_patch.h"

#include "gmx/engine/partition_patch.h"
#include "gmx/engine/trace_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/mirror/mirror.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/collision_property_sites.h"
#include "gmx/server/entities.h"
#include "gmx/vphysics/constraint_frames.h"

#include <array>
#include <cstring>
#include <format>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

namespace gmx::server
{
	namespace
	{
		// SurroundingBoundsType_t: hitboxes are posed in world space, game code can do anything
		constexpr std::uint8_t UseHitboxes = 2;
		constexpr std::uint8_t UseGameCode = 4;

		constexpr std::int32_t DirtySurroundingBounds = 1 << 14;

		// CCollisionProperty::UpdatePartition's
		constexpr double PartitionBloat = 1.0;

		// m_rgflCoordinateFrame's translation
		constexpr std::array<int, 3> FrameOrigin = {3, 7, 11};

		// CBoneCache::m_timeValid
		constexpr double BonesStale = -1.0;

		// SOLID_CUSTOM, FSOLID_CUSTOMRAYTEST | FSOLID_CUSTOMBOXTEST: the entity's own TestCollision, game code
		constexpr int SolidCustom = 5;
		constexpr int CustomTests = 0x3;

		using BoundsFn = void (*)(std::byte* collision, float* mins, float* maxs);
		using CollideableIntFn = int (*)(void* collideable);
		using GetBoneCacheFn = void* (*)(void* handle);

		struct State
		{
			std::uintptr_t vtable = 0;
			std::uintptr_t networkedVTable = 0;
			std::uintptr_t animatingTestHitboxes = 0;
			GetBoneCacheFn getBoneCache = nullptr;
			// the game's layout (collision_property_sites.h)
			int testHitboxesSlot = 0;
			int getSolidSlot = 0;
			int getSolidFlagsSlot = 0;
			std::ptrdiff_t outer = 0;
			std::ptrdiff_t surroundType = 0;
			std::ptrdiff_t surroundingMins = 0;
			std::ptrdiff_t surroundingMaxs = 0;
			std::ptrdiff_t boneCacheHandle = 0;
			std::optional<Detour> detour;
			BoundsFn original = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		math::Vector3f FloatsAt(const std::byte* base, std::ptrdiff_t offset)
		{
			math::Vector3f v;
			std::memcpy(&v, base + offset, sizeof(v));
			return v;
		}

		void Put(float* out, const math::Vector3f& v)
		{
			out[0] = v.x;
			out[1] = v.y;
			out[2] = v.z;
		}

		/// The entity's float origin and matrix translation at 0 while this lives
		class AtOrigin
		{
		public:
			AtOrigin(Entities& entities, std::byte* entity)
				: origin_(entities.AbsOrigin(entity)), frame_(entities.CoordinateFrame(entity)), savedOrigin_(*origin_)
			{
				for (std::size_t i = 0; i < 3; ++i)
				{
					savedFrame_[i] = frame_[FrameOrigin[i]];
					frame_[FrameOrigin[i]] = 0.0f;
				}
				*origin_ = {};
			}

			~AtOrigin()
			{
				*origin_ = savedOrigin_;
				for (std::size_t i = 0; i < 3; ++i)
					frame_[FrameOrigin[i]] = savedFrame_[i];
			}

			AtOrigin(const AtOrigin&) = delete;
			AtOrigin& operator=(const AtOrigin&) = delete;

		private:
			math::Vector3f* origin_;
			float* frame_;
			math::Vector3f savedOrigin_;
			std::array<float, 3> savedFrame_;
		};

		void WorldSpaceSurroundingBoundsHook(std::byte* collision, float* mins, float* maxs)
		{
			auto& state = Current();
			auto entities = TrackedEntities();
			auto outer = ReadAt<std::byte*>(reinterpret_cast<std::uintptr_t>(collision + state.outer));
			auto type = static_cast<std::uint8_t>(collision[state.surroundType]);
			bool tracked = entities && outer && entities->Origins().Tracks(entities->AbsOrigin(outer));
			if (!tracked || type == UseHitboxes || type == UseGameCode || entities->AbsTransformDirty(outer))
			{
				if (tracked)
					entities->ForgetSurroundingBounds(outer);
				return state.original(collision, mins, maxs);
			}

			auto origin = entities->Origin(outer);
			if (!vphysics::IsFar(origin))
			{
				entities->ForgetSurroundingBounds(outer);
				return state.original(collision, mins, maxs);
			}

			if (entities->EngineFlags(outer) & DirtySurroundingBounds)
			{
				// what it keeps is relative to the origin, and exact there
				AtOrigin scope(*entities, outer);
				state.original(collision, mins, maxs);
			}
			else
			{
				state.original(collision, mins, maxs);
			}

			SurroundingBounds bounds{.doubleMins = origin + math::Vector3d(FloatsAt(collision, state.surroundingMins)),
				.doubleMaxs = origin + math::Vector3d(FloatsAt(collision, state.surroundingMaxs))};
			bounds.mins = mirror::Narrow(bounds.doubleMins);
			bounds.maxs = mirror::Narrow(bounds.doubleMaxs);
			Put(mins, bounds.mins);
			Put(maxs, bounds.maxs);
			entities->SetSurroundingBounds(outer, bounds);
		}

		int CallInt(void* collideable, int slot)
		{
			auto vtable = ReadAt<const std::uintptr_t*>(reinterpret_cast<std::uintptr_t>(collideable));
			return reinterpret_cast<CollideableIntFn>(vtable[slot])(collideable);
		}

		/// For an entity whose hitboxes are CBaseAnimating's: its bones, posed again the next time they're asked for
		bool MakeBonesStale(std::byte* entity)
		{
			const auto& state = Current();
			auto vtable = ReadAt<const std::uintptr_t*>(reinterpret_cast<std::uintptr_t>(entity));
			if (!state.getBoneCache || vtable[state.testHitboxesSlot] != state.animatingTestHitboxes)
				return false;
			auto cache = static_cast<std::byte*>(state.getBoneCache(ReadAt<void*>(reinterpret_cast<std::uintptr_t>(entity + state.boneCacheHandle))));
			if (cache)
				std::memcpy(cache, &BonesStale, sizeof(BonesStale));
			return true;
		}

	}

	bool PoseBonesAgain(std::byte* entity)
	{
		const auto& state = Current();
		if (!state.getBoneCache)
			return false;
		// per vtable, they're few
		thread_local std::unordered_map<std::uintptr_t, bool> animating;
		auto vtable = ReadAt<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(entity));
		auto [known, added] = animating.try_emplace(vtable, false);
		if (added)
			known->second = platform::DerivesFrom(entity, "CBaseAnimating");
		if (!known->second)
			return false;
		auto cache = static_cast<std::byte*>(state.getBoneCache(ReadAt<void*>(reinterpret_cast<std::uintptr_t>(entity + state.boneCacheHandle))));
		if (cache)
			std::memcpy(cache, &BonesStale, sizeof(BonesStale));
		return true;
	}

	namespace
	{
		struct Moved
		{
			std::unique_ptr<AtOrigin> scope;
			std::byte* entity;
			bool hitboxes;
		};

		thread_local std::vector<Moved> atOrigin;

		/// For a trace: a far server entity, unless it tests collisions in its own code
		bool CollideableToOrigin(void* collideable, math::Vector3d* origin, bool* hitboxes)
		{
			const auto& state = Current();
			auto entities = TrackedEntities();
			auto vtable = ReadAt<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(collideable));
			if (!entities || (vtable != state.vtable && vtable != state.networkedVTable))
				return false;

			auto outer = ReadAt<std::byte*>(reinterpret_cast<std::uintptr_t>(collideable) + state.outer);
			if (!outer || !entities->Origins().Tracks(entities->AbsOrigin(outer)) || entities->AbsTransformDirty(outer))
				return false;
			auto position = entities->Origin(outer);
			if (!vphysics::IsFar(position))
				return false;
			if (CallInt(collideable, state.getSolidSlot) == SolidCustom || (CallInt(collideable, state.getSolidFlagsSlot) & CustomTests))
				return false;

			atOrigin.push_back({std::make_unique<AtOrigin>(*entities, outer), outer, false});
			// posed at the origin for the clip
			atOrigin.back().hitboxes = MakeBonesStale(outer);
			*hitboxes = atOrigin.back().hitboxes;
			*origin = position;
			return true;
		}

		void CollideableBack(void*)
		{
			auto moved = std::move(atOrigin.back());
			atOrigin.pop_back();
			moved.scope.reset();
			// and where it really is for everyone else
			if (moved.hitboxes)
				MakeBonesStale(moved.entity);
		}

		std::optional<partition::Bounds> ElementBounds(void* entity, const float* mins, const float* maxs)
		{
			auto entities = TrackedEntities();
			auto bounds = entities ? entities->SurroundingBoundsOf(static_cast<std::byte*>(entity)) : nullptr;
			// UpdatePartition bloats them by a unit, adding to the float origin itself: its own rounding off
			math::Vector3d bloat{PartitionBloat, PartitionBloat, PartitionBloat};
			partition::Bounds bloated{bounds ? bounds->doubleMins - bloat : math::Vector3d{}, bounds ? bounds->doubleMaxs + bloat : math::Vector3d{}};
			if (!bounds || !SameWithinFloat(math::Vector3f{mins[0], mins[1], mins[2]}, bloated.min) ||
				!SameWithinFloat(math::Vector3f{maxs[0], maxs[1], maxs[2]}, bloated.max))
				return std::nullopt;
			return bloated;
		}

		/// Each of the game's numbers into its field, or the first one missing
		std::expected<void, std::string> ResolveLayout(State& state)
		{
			std::string missing;
			auto take = [&](const auto& value, auto& into) {
				auto got = value.Get();
				if (got)
					into = *got;
				else if (missing.empty())
					missing = got.error();
			};
			take(sites::TestHitboxesSlot, state.testHitboxesSlot);
			take(sites::GetSolidSlot, state.getSolidSlot);
			take(sites::GetSolidFlagsSlot, state.getSolidFlagsSlot);
			take(sites::CollisionOuter, state.outer);
			take(sites::SurroundType, state.surroundType);
			take(sites::SurroundingMins, state.surroundingMins);
			take(sites::SurroundingMaxs, state.surroundingMaxs);
			take(sites::BoneCacheHandle, state.boneCacheHandle);
			if (!missing.empty())
				return std::unexpected(missing);
			return {};
		}
	}

	std::expected<CollisionPropertySites, std::string> CollisionPropertySites::Locate(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CCollisionProperty");
		if (!vtable)
			return std::unexpected(vtable.error());

		// what CBaseEntity's m_Collision really is
		auto networkedClass = sites::NetworkedCollisionClass.Get();
		if (!networkedClass)
			return std::unexpected(networkedClass.error());
		auto networked = platform::FindVTable(image, *networkedClass);
		if (!networked)
			return std::unexpected(networked.error());

		auto bounds = sites::WorldSpaceSurroundingBounds.Resolve(image);
		if (!bounds)
			return std::unexpected(bounds.error());
		auto function = bounds->Address();

		auto computeCall = bounds->Capture<std::uintptr_t>("computeSurroundingBox");
		if (!computeCall)
			return std::unexpected(computeCall.error());
		if (auto compute = sites::ComputeSurroundingBox.ResolveAt(*computeCall); !compute)
			return std::unexpected(compute.error());

		auto animating = platform::FindVTable(image, "CBaseAnimating");
		if (!animating)
			return std::unexpected(animating.error());
		auto testHitboxesSlot = sites::TestHitboxesSlot.Get();
		if (!testHitboxesSlot)
			return std::unexpected(testHitboxesSlot.error());
		auto testHitboxes = (*animating)[*testHitboxesSlot];
		auto call = sites::GetBoneCacheCall.ResolveIn({reinterpret_cast<const std::byte*>(testHitboxes), 0x100});
		if (!call)
			return std::unexpected(call.error());
		auto getBoneCacheAt = call->Capture<std::uintptr_t>("getBoneCache");
		if (!getBoneCacheAt)
			return std::unexpected(getBoneCacheAt.error());
		auto getBoneCache = sites::GetBoneCache.ResolveAt(*getBoneCacheAt);
		if (!getBoneCache)
			return std::unexpected(getBoneCache.error());
		auto studio = getBoneCache->Capture<std::uintptr_t>("studioGetBoneCache");
		if (!studio)
			return std::unexpected(studio.error());

		return CollisionPropertySites{.vtable = reinterpret_cast<std::uintptr_t>(*vtable),
			.networkedVTable = reinterpret_cast<std::uintptr_t>(*networked), .worldSpaceSurroundingBounds = function,
			.animatingTestHitboxes = testHitboxes, .studioGetBoneCache = *studio};
	}

	std::expected<void, std::string> CollisionPropertyPatch::Apply(const ModuleImage& image)
	{
		auto found = CollisionPropertySites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto& state = Current();
		if (auto layout = ResolveLayout(state); !layout)
			return layout;

		auto detour = Detour::Create(reinterpret_cast<void*>(found->worldSpaceSurroundingBounds),
			reinterpret_cast<void*>(&WorldSpaceSurroundingBoundsHook));
		if (!detour)
			return std::unexpected(detour.error());

		state.vtable = found->vtable;
		state.networkedVTable = found->networkedVTable;
		state.animatingTestHitboxes = found->animatingTestHitboxes;
		state.getBoneCache = reinterpret_cast<GetBoneCacheFn>(found->studioGetBoneCache);
		state.original = detour->Original<BoundsFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));

		engine::SetElementBoundsProvider(&ElementBounds);
		engine::SetCollideableMover(&CollideableToOrigin, &CollideableBack);
		return {};
	}
}
