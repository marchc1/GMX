#include "gmx/server/collision_property_patch.h"

#include "gmx/engine/partition_patch.h"
#include "gmx/engine/trace_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/entities.h"
#include "gmx/vphysics/constraint_frames.h"

#include <array>
#include <cstring>
#include <format>
#include <memory>
#include <optional>
#include <vector>

namespace gmx::server
{
	namespace
	{
		// ICollideable::WorldSpaceSurroundingBounds
		constexpr int WorldSpaceSurroundingBoundsSlot = 17;

		// Its whole dirty branch: the outer entity's flags, ComputeSurroundingBox, then the relative bounds kept
		constexpr const char* WorldSpaceSurroundingBoundsPattern =
			"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 20 48 8B 01 49 8B F0 48 8B EA 48 8B D9 FF 50 50 "
			"48 8B 53 08 48 8B F8 8B 82 90 01 00 00 8B C8 C1 E9 0E F6 C1 01 0F 84 ?? ?? ?? ?? 0F BA F0 0E 4C 8B C6 "
			"89 82 90 01 00 00 48 8B CB 48 8B D5 E8 ?? ?? ?? ?? F3 0F 10 45 00 F3 0F 5C 07 F3 0F 11 43 7C "
			"F3 0F 10 4D 04 F3 0F 5C 4F 04 F3 0F 11 8B 80 00 00 00 F3 0F 10 45 08 F3 0F 5C 47 08 F3 0F 11 83 84 00 00 00 "
			"F3 0F 10 0E F3 0F 5C 0F F3 0F 11 8B 88 00 00 00";
		constexpr std::size_t ComputeSurroundingBoxCall = 81;

		// ComputeSurroundingBox: SOLID_CUSTOM, then the surround type
		constexpr const char* ComputeSurroundingBoxPattern =
			"48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8B 01 49 8B F0 48 8B FA 48 8B D9 FF 50 68 83 F8 05 75 ?? "
			"80 7B 48 04";

		// CCollisionProperty
		constexpr std::ptrdiff_t Outer = 0x8;
		constexpr std::ptrdiff_t SurroundType = 0x48;
		constexpr std::ptrdiff_t SurroundingMins = 0x7C;
		constexpr std::ptrdiff_t SurroundingMaxs = 0x88;

		// SurroundingBoundsType_t: hitboxes are posed in world space, game code can do anything
		constexpr std::uint8_t UseHitboxes = 2;
		constexpr std::uint8_t UseGameCode = 4;

		constexpr std::int32_t DirtySurroundingBounds = 1 << 14;

		// CCollisionProperty::UpdatePartition's
		constexpr double PartitionBloat = 1.0;

		// m_rgflCoordinateFrame's translation
		constexpr std::array<int, 3> FrameOrigin = {3, 7, 11};

		// ICollideable::GetSolid, GetSolidFlags
		constexpr int GetSolidSlot = 13;
		constexpr int GetSolidFlagsSlot = 14;
		// SOLID_CUSTOM, FSOLID_CUSTOMRAYTEST | FSOLID_CUSTOMBOXTEST: the entity's own TestCollision, game code
		constexpr int SolidCustom = 5;
		constexpr int CustomTests = 0x3;

		using BoundsFn = void (*)(std::byte* collision, float* mins, float* maxs);
		using CollideableIntFn = int (*)(void* collideable);

		struct State
		{
			std::uintptr_t vtable = 0;
			std::uintptr_t networkedVTable = 0;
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
			auto outer = ReadAt<std::byte*>(reinterpret_cast<std::uintptr_t>(collision + Outer));
			auto type = static_cast<std::uint8_t>(collision[SurroundType]);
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

			SurroundingBounds bounds{.doubleMins = origin + math::Vector3d(FloatsAt(collision, SurroundingMins)),
				.doubleMaxs = origin + math::Vector3d(FloatsAt(collision, SurroundingMaxs))};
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

		thread_local std::vector<std::unique_ptr<AtOrigin>> atOrigin;

		/// For a trace: a far server entity, unless it tests collisions in its own code
		bool CollideableToOrigin(void* collideable, math::Vector3d* origin)
		{
			auto entities = TrackedEntities();
			auto vtable = ReadAt<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(collideable));
			if (!entities || (vtable != Current().vtable && vtable != Current().networkedVTable))
				return false;

			auto outer = ReadAt<std::byte*>(reinterpret_cast<std::uintptr_t>(collideable) + Outer);
			if (!outer || !entities->Origins().Tracks(entities->AbsOrigin(outer)) || entities->AbsTransformDirty(outer))
				return false;
			auto position = entities->Origin(outer);
			if (!vphysics::IsFar(position))
				return false;
			if (CallInt(collideable, GetSolidSlot) == SolidCustom || (CallInt(collideable, GetSolidFlagsSlot) & CustomTests))
				return false;

			atOrigin.push_back(std::make_unique<AtOrigin>(*entities, outer));
			*origin = position;
			return true;
		}

		void CollideableBack(void*)
		{
			atOrigin.pop_back();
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

		std::expected<void, std::string> Matches(std::uintptr_t function, const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", what, signature.error()));
			std::span<const std::byte> code{reinterpret_cast<const std::byte*>(function), 0x200};
			if (!signature->MatchesStartOf(code))
				return std::unexpected(std::format("{} doesn't look as expected", what));
			return {};
		}
	}

	std::expected<CollisionPropertySites, std::string> CollisionPropertySites::Locate(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CCollisionProperty");
		if (!vtable)
			return std::unexpected(vtable.error());

		// what CBaseEntity's m_Collision really is
		auto networked = platform::FindVTable(image, "NetworkVar_m_Collision@CBaseEntity");
		if (!networked)
			return std::unexpected(networked.error());

		auto function = (*vtable)[WorldSpaceSurroundingBoundsSlot];
		if (auto matched = Matches(function, WorldSpaceSurroundingBoundsPattern, "CCollisionProperty::WorldSpaceSurroundingBounds"); !matched)
			return std::unexpected(matched.error());

		auto compute = CallTarget(function + ComputeSurroundingBoxCall);
		if (!compute)
			return std::unexpected(compute.error());
		if (auto matched = Matches(*compute, ComputeSurroundingBoxPattern, "CCollisionProperty::ComputeSurroundingBox"); !matched)
			return std::unexpected(matched.error());

		return CollisionPropertySites{.vtable = reinterpret_cast<std::uintptr_t>(*vtable),
			.networkedVTable = reinterpret_cast<std::uintptr_t>(*networked), .worldSpaceSurroundingBounds = function};
	}

	std::expected<void, std::string> CollisionPropertyPatch::Apply(const ModuleImage& image)
	{
		auto sites = CollisionPropertySites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(sites->worldSpaceSurroundingBounds),
			reinterpret_cast<void*>(&WorldSpaceSurroundingBoundsHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto& state = Current();
		state.vtable = sites->vtable;
		state.networkedVTable = sites->networkedVTable;
		state.original = detour->Original<BoundsFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));

		engine::SetElementBoundsProvider(&ElementBounds);
		engine::SetCollideableMover(&CollideableToOrigin, &CollideableBack);
		return {};
	}
}
