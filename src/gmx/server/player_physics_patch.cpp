#include "gmx/server/player_physics_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/datadesc.h"
#include "gmx/server/entities.h"
#include "gmx/vphysics/constraint_frames.h"

#include <algorithm>
#include <format>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>

namespace gmx::server
{
	namespace
	{
		// sub_1803FA060 in 2026.09.17: sv_turbophysics, then the shadow's position
		constexpr const char* ShadowUpdatePattern =
			"40 55 57 41 56 48 8D AC 24 50 FF FF FF 48 81 EC B0 01 00 00 48 8B 05 ?? ?? ?? ?? 4C 8B F1 4C 8B 40 78 "
			"48 8D 48 78 48 8B FA 4D 85 C0";
		// ...and its stuck checks: UTIL_TraceEntity(..., MASK_PLAYERSOLID, ..., COLLISION_GROUP_PLAYER_MOVEMENT)
		constexpr const char* StuckTracePattern = "41 B9 0B 40 01 02";
		constexpr std::size_t ShadowUpdateReach = 0xB00;

		// sub_1803F5680: if (!m_pPhysicsController) return, then GetAbsOrigin()
		constexpr const char* PostThinkPattern =
			"48 8B C4 48 89 58 20 55 48 8D 68 98 48 81 EC 60 01 00 00 48 83 B9 ?? ?? 00 00 00 48 8B D9 0F 84";

		// where CBasePlayer's vtable may hold VPhysicsShadowUpdate
		constexpr std::size_t VTableReach = 0x400;

		using ShadowUpdateFn = void (*)(std::byte* player, void* physics);
		using PostThinkFn = void (*)(std::byte* player);

		struct State
		{
			PlayerPhysicsSites sites;
			std::optional<Detour> shadowDetour;
			std::optional<Detour> postThinkDetour;
			ShadowUpdateFn originalShadowUpdate = nullptr;
			PostThinkFn originalPostThink = nullptr;
			/// m_oldOrigin's float and double as the last frame left them
			std::unordered_map<std::byte*, std::pair<math::Vector3f, math::Vector3d>> oldOrigins;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		thread_local bool framed = false;

		math::Vector3f& FloatsAt(std::byte* entity, std::ptrdiff_t offset)
		{
			return *reinterpret_cast<math::Vector3f*>(entity + offset);
		}

		void PutTranslation(float* frame, const math::Vector3f& origin)
		{
			frame[3] = origin.x;
			frame[7] = origin.y;
			frame[11] = origin.z;
		}

		/// For the length of a call, the player's floats are relative to its double origin
		class PlayerFrame
		{
		public:
			/// Null when the player isn't far out, or can't be framed
			static std::optional<PlayerFrame> Enter(std::byte* player)
			{
				auto entities = TrackedEntities();
				if (!entities || !player || framed || !entities->Origins().Tracks(entities->AbsOrigin(player)) ||
					entities->AbsTransformDirty(player))
					return std::nullopt;
				auto& sites = Current().sites;
				auto origin = entities->Origin(player);
				// parented: m_vecOrigin isn't the origin
				if (!vphysics::IsFar(origin) || !mirror::SameBits(FloatsAt(player, sites.localOrigin), *entities->AbsOrigin(player)))
					return std::nullopt;
				return std::optional<PlayerFrame>(std::in_place, *entities, player, origin);
			}

			PlayerFrame(Entities& entities, std::byte* player, const math::Vector3d& origin)
				: entities_(entities), player_(player), origin_(origin)
			{
				auto& state = Current();
				auto& abs = *entities.AbsOrigin(player);
				auto& old = FloatsAt(player, state.sites.oldOrigin);
				// m_oldOrigin is a copy of an earlier origin, far out the same float as the current one
				math::Vector3d oldValue(old);
				auto known = state.oldOrigins.find(player);
				if (known != state.oldOrigins.end() && mirror::SameBits(known->second.first, old))
					oldValue = known->second.second;
				else if (mirror::SameBits(old, abs))
					oldValue = origin;

				abs = {};
				FloatsAt(player, state.sites.localOrigin) = {};
				PutTranslation(entities.CoordinateFrame(player), {});
				old = mirror::Narrow(oldValue - origin);
				// whatever reads the player's double meanwhile still gets it
				entities.AcceptOrigin(player, origin);
				framed = true;
				queries_.emplace(origin);
			}

			~PlayerFrame()
			{
				queries_.reset();
				framed = false;
				auto& state = Current();
				auto& abs = *entities_.AbsOrigin(player_);
				auto& old = FloatsAt(player_, state.sites.oldOrigin);
				auto moved = Absolute(abs);
				auto oldMoved = Absolute(old);
				abs = mirror::Narrow(moved);
				FloatsAt(player_, state.sites.localOrigin) = abs;
				PutTranslation(entities_.CoordinateFrame(player_), abs);
				old = mirror::Narrow(oldMoved);
				state.oldOrigins[player_] = {old, oldMoved};
				entities_.AcceptOrigin(player_, moved);
			}

			PlayerFrame(const PlayerFrame&) = delete;
			PlayerFrame& operator=(const PlayerFrame&) = delete;

			math::Vector3d Absolute(const math::Vector3f& relative) const { return origin_ + math::Vector3d(relative); }

		private:
			Entities& entities_;
			std::byte* player_;
			math::Vector3d origin_;
			std::optional<engine::QueryFrame> queries_;
		};

		void ShadowUpdateHook(std::byte* player, void* physics)
		{
			auto& state = Current();
			auto frame = PlayerFrame::Enter(player);
			state.originalShadowUpdate(player, physics);
		}

		void PostThinkHook(std::byte* player)
		{
			auto& state = Current();
			std::optional<math::Vector3d> target;
			{
				auto frame = PlayerFrame::Enter(player);
				state.originalPostThink(player);
				if (frame)
					target = frame->Absolute(FloatsAt(player, state.sites.physicsTarget));
			}
			if (!target)
				return;

			// the player's physics shadow is sent there once the commands have run
			auto floats = mirror::Narrow(*target);
			FloatsAt(player, state.sites.physicsTarget) = floats;
			TrackedEntities()->SetStandIn(player, floats, *target);
		}
	}

	std::expected<PlayerPhysicsSites, std::string> PlayerPhysicsSites::Locate(const ModuleImage& image)
	{
		auto shadowSignature = Signature::Parse(ShadowUpdatePattern);
		auto stuck = Signature::Parse(StuckTracePattern);
		auto postThinkSignature = Signature::Parse(PostThinkPattern);
		if (!shadowSignature || !stuck || !postThinkSignature)
			return std::unexpected("player physics signatures don't parse");
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());

		auto offset = shadowSignature->FindUnique(image.code);
		if (!offset)
			return std::unexpected(std::format("CBasePlayer::VPhysicsShadowUpdate: {}", offset.error()));
		auto shadowUpdate = code + *offset;
		if (stuck->FindAll({reinterpret_cast<const std::byte*>(shadowUpdate), ShadowUpdateReach}).empty())
			return std::unexpected("CBasePlayer::VPhysicsShadowUpdate has no stuck trace");

		auto vtable = platform::FindVTable(image, "CBasePlayer");
		if (!vtable)
			return std::unexpected(vtable.error());
		std::span<const std::uintptr_t> slots{*vtable, VTableReach};
		if (std::ranges::find(slots, shadowUpdate) == slots.end())
			return std::unexpected("CBasePlayer's vtable doesn't hold VPhysicsShadowUpdate");

		auto postThinkOffset = postThinkSignature->FindUnique(image.code);
		if (!postThinkOffset)
			return std::unexpected(std::format("CBasePlayer::PostThinkVPhysics: {}", postThinkOffset.error()));

		auto localOrigin = FindDataDescOffset(image, "m_vecOrigin", FieldType::Vector);
		if (!localOrigin)
			return std::unexpected(std::format("CBaseEntity::m_vecOrigin: {}", localOrigin.error()));
		auto oldOrigin = FindDataDescOffset(image, "m_oldOrigin", FieldType::PositionVector);
		if (!oldOrigin)
			return std::unexpected(std::format("CBasePlayer::m_oldOrigin: {}", oldOrigin.error()));
		auto physicsTarget = FindDataDescOffset(image, "m_vNewVPhysicsPosition", FieldType::Unchecked);
		if (!physicsTarget)
			return std::unexpected(std::format("CBasePlayer::m_vNewVPhysicsPosition: {}", physicsTarget.error()));

		return PlayerPhysicsSites{
			.shadowUpdate = shadowUpdate,
			.postThink = code + *postThinkOffset,
			.localOrigin = *localOrigin,
			.oldOrigin = *oldOrigin,
			.physicsTarget = *physicsTarget,
		};
	}

	std::expected<void, std::string> PlayerPhysicsPatch::Apply(const ModuleImage& image)
	{
		auto sites = PlayerPhysicsSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto shadowDetour = Detour::Create(reinterpret_cast<void*>(sites->shadowUpdate), reinterpret_cast<void*>(&ShadowUpdateHook));
		if (!shadowDetour)
			return std::unexpected(shadowDetour.error());
		auto postThinkDetour = Detour::Create(reinterpret_cast<void*>(sites->postThink), reinterpret_cast<void*>(&PostThinkHook));
		if (!postThinkDetour)
			return std::unexpected(postThinkDetour.error());

		auto& state = Current();
		state.sites = *sites;
		state.originalShadowUpdate = shadowDetour->Original<ShadowUpdateFn>();
		state.originalPostThink = postThinkDetour->Original<PostThinkFn>();
		if (auto enabled = shadowDetour->Enable(); !enabled)
			return enabled;
		state.shadowDetour.emplace(std::move(*shadowDetour));
		if (auto enabled = postThinkDetour->Enable(); !enabled)
			return enabled;
		state.postThinkDetour.emplace(std::move(*postThinkDetour));
		return {};
	}
}
