#include "gmx/server/explosions_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/mirror/mirror.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/entities.h"
#include "gmx/server/entity_frame.h"
#include "gmx/server/lua_stored_vectors.h"
#include "gmx/vphysics/constraint_frames.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <vector>

namespace gmx::server
{
	namespace
	{
		// ::RadiusDamage: g_pGameRules->RadiusDamage(info, vecSrc, flRadius, iClassIgnore, pEntityIgnore), then the
		// blast's sound
		constexpr const char* RadiusDamagePattern =
			"48 89 5C 24 08 57 48 83 EC 50 48 8B 84 24 80 00 00 00 48 8B D9 48 8B 0D ?? ?? ?? ?? 48 8B FA 4C 8B C2 "
			"48 89 44 24 28 0F 29 74 24 40 0F 28 DA 48 8B D3 44 89 4C 24 20 4C 8B 11 0F 28 F2 41 FF 92 18 02 00 00";

		// CSoundEnt::InsertSound(SOUND_COMBAT | SOUND_CONTEXT_EXPLOSION, vecSrc, ...) at its end
		constexpr const char* InsertSoundCallPattern = "B9 01 00 00 02 44 89 4C 24 28 F3 44 0F 2C C1 48 89 44 24 20 E8";
		constexpr std::size_t InsertSoundReach = 0xD0;

		// CTakeDamageInfo: m_vecDamagePosition, m_vecReportedPosition
		constexpr std::ptrdiff_t DamagePositionOffset = 0x0C;
		constexpr std::ptrdiff_t ReportedPositionOffset = 0x18;
		// m_hInflictor
		constexpr std::ptrdiff_t InflictorOffset = 0x24;

		// CBaseEntity's vtable: WorldSpaceCenter, CCollisionProperty's inlined
		constexpr int WorldSpaceCenterSlot = 0x4B8 / 8;
		constexpr const char* WorldSpaceCenterPattern = "48 89 5C 24 08 48 89 74 24 10 57 48 83 EC 20 48 8D 99 E8 01 00 00 E8";

		// what the sphere query can still find past the radius: an entity's bounds around its origin
		constexpr double Reach = 1024.0;

		using RadiusDamageFn = void (*)(std::byte* info, const float* source, float radius, int classIgnore, void* ignore);
		using InsertSoundFn = void (*)(int type, const float* origin, int volume, float duration, void* owner, int channel, void* target);
		using WorldSpaceCenterFn = const float* (*)(std::byte* entity);

		struct State
		{
			std::optional<Detour> detour;
			std::optional<Detour> soundDetour;
			RadiusDamageFn original = nullptr;
			InsertSoundFn originalSound = nullptr;
			WorldSpaceCenterFn worldSpaceCenter = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		math::Vector3f& FloatsAt(std::byte* info, std::ptrdiff_t offset)
		{
			return *reinterpret_cast<math::Vector3f*>(info + offset);
		}

		double Largest(const math::Vector3d& v)
		{
			return std::max({std::abs(v.x), std::abs(v.y), std::abs(v.z)});
		}

		void PlaceAround(EntityFrame& frame, Entities& entities, const math::Vector3d& centre, double radius)
		{
			std::vector<std::byte*> near;
			double reach = radius + Reach;
			entities.ForEach([&](std::byte* entity) {
				if (!entities.Origins().Tracks(entities.AbsOrigin(entity)))
					return;
				auto offset = entities.Origin(entity) - centre;
				if (offset.x * offset.x + offset.y * offset.y + offset.z * offset.z <= reach * reach)
					near.push_back(entity);
			});
			for (auto* entity : near)
				frame.Place(entity);
		}

		/// The info's positions, relative to the frame while it runs
		class InfoInFrame
		{
		public:
			InfoInFrame(std::byte* info, EntityFrame& frame) : info_(info), frame_(frame)
			{
				Move(DamagePositionOffset, false, saved_[0]);
				Move(ReportedPositionOffset, true, saved_[1]);
			}

			~InfoInFrame()
			{
				FloatsAt(info_, DamagePositionOffset) = saved_[0];
				FloatsAt(info_, ReportedPositionOffset) = saved_[1];
				for (bool reported : {false, true})
					frame_.SetDamageAtOrigin(reported, savedAtOrigin_[reported]);
			}

			InfoInFrame(const InfoInFrame&) = delete;
			InfoInFrame& operator=(const InfoInFrame&) = delete;

		private:
			void Move(std::ptrdiff_t offset, bool reported, math::Vector3f& saved)
			{
				const auto& origin = frame_.Origin();
				auto& floats = FloatsAt(info_, offset);
				saved = floats;
				savedAtOrigin_[reported] = frame_.DamageAtOrigin(reported);
				math::Vector3d position(floats);
				if (auto kept = DamagePosition(info_, reported))
					position = *kept;
				// unset, or already relative
				else if (Largest(position) == 0.0 || Largest(position) <= Largest(origin) * 0.5)
					return;
				floats = mirror::Narrow(position - origin);
				// util.BlastDamage reports the centre, which the frame is at
				frame_.SetDamageAtOrigin(reported, floats.x == 0.0f && floats.y == 0.0f && floats.z == 0.0f);
			}

			std::byte* info_;
			EntityFrame& frame_;
			math::Vector3f saved_[2];
			bool savedAtOrigin_[2] = {};
		};

		math::Vector3f GameCentre(std::byte* entity)
		{
			const float* centre = Current().worldSpaceCenter(entity);
			return {centre[0], centre[1], centre[2]};
		}

		/// A blast the game makes itself is centred on what made it: its origin or its centre, plus whatever the caller
		/// added
		std::optional<math::Vector3d> CentreFromInflictor(Entities& entities, std::byte* info, const math::Vector3f& floats)
		{
			auto* inflictor = entities.FromHandle(*reinterpret_cast<const std::uint32_t*>(info + InflictorOffset));
			if (!inflictor || !entities.Origins().Tracks(entities.AbsOrigin(inflictor)))
				return std::nullopt;
			// works the transform out first if it's stale
			auto gameCentre = GameCentre(inflictor);
			auto gameOrigin = *entities.AbsOrigin(inflictor);
			auto origin = entities.Origin(inflictor);
			if (!vphysics::IsFar(origin))
				return std::nullopt;
			std::optional<math::Vector3d> centre;
			{
				EntityFrame frame(entities, origin);
				if (frame.Place(inflictor))
					centre = origin + math::Vector3d(GameCentre(inflictor));
			}

			std::optional<math::Vector3d> best;
			double closest = Reach;
			auto consider = [&](const math::Vector3d& value, const math::Vector3f& game) {
				auto added = math::Vector3d(floats) - math::Vector3d(game);
				if (Largest(added) >= closest)
					return;
				closest = Largest(added);
				best = value + added;
			};
			if (centre)
				consider(*centre, gameCentre);
			consider(origin, gameOrigin);
			return best;
		}

		/// In a frame at the centre, with what's in reach placed
		void RunAt(Entities& entities, const math::Vector3d& centre, std::byte* info, float radius, int classIgnore, void* ignore)
		{
			EntityFrame frame(entities, centre);
			PlaceAround(frame, entities, centre, radius);
			InfoInFrame relative(info, frame);
			const float zero[3] = {};
			Current().original(info, zero, radius, classIgnore, ignore);
		}

		void RadiusDamageHook(std::byte* info, const float* source, float radius, int classIgnore, void* ignore)
		{
			auto& state = Current();
			auto entities = TrackedEntities();
			if (!entities || !info || !source || !std::isfinite(radius))
				return state.original(info, source, radius, classIgnore, ignore);

			math::Vector3f floats{source[0], source[1], source[2]};
			auto* active = EntityFrame::Active();
			if (active && !active->Suspended())
			{
				// from something the frame didn't place
				if (Largest(math::Vector3d(floats)) > Largest(active->Origin()) * 0.5)
				{
					active->Suspend();
					auto centre = CentreFromInflictor(*entities, info, floats).value_or(math::Vector3d(floats));
					RunAt(*entities, centre, info, radius, classIgnore, ignore);
					active->Resume();
					return;
				}
				PlaceAround(*active, *entities, active->Origin() + math::Vector3d(floats), radius);
				InfoInFrame relative(info, *active);
				return state.original(info, source, radius, classIgnore, ignore);
			}

			math::Vector3d centre(floats);
			if (!vphysics::IsFar(centre))
				return state.original(info, source, radius, classIgnore, ignore);
			RunAt(*entities, CentreFromInflictor(*entities, info, floats).value_or(centre), info, radius, classIgnore, ignore);
		}

		/// AI hears sounds made in a frame where they are in the world
		void InsertSoundHook(int type, const float* origin, int volume, float duration, void* owner, int channel, void* target)
		{
			auto& state = Current();
			auto* active = EntityFrame::Active();
			if (!active || active->Suspended() || !origin)
				return state.originalSound(type, origin, volume, duration, owner, channel, target);
			auto world = mirror::Narrow(active->Origin() + math::Vector3d(math::Vector3f{origin[0], origin[1], origin[2]}));
			state.originalSound(type, &world.x, volume, duration, owner, channel, target);
		}
	}

	std::expected<ExplosionsSites, std::string> ExplosionsSites::Locate(const ModuleImage& image)
	{
		auto pattern = Signature::Parse(RadiusDamagePattern);
		if (!pattern)
			return std::unexpected(pattern.error());
		auto at = pattern->FindUnique(image.code);
		if (!at)
			return std::unexpected(std::format("::RadiusDamage: {}", at.error()));
		auto radiusDamage = reinterpret_cast<std::uintptr_t>(image.code.data()) + *at;

		auto soundCall = Signature::Parse(InsertSoundCallPattern);
		if (!soundCall)
			return std::unexpected(soundCall.error());
		auto calls = soundCall->FindAll({reinterpret_cast<const std::byte*>(radiusDamage), InsertSoundReach});
		if (calls.size() != 1)
			return std::unexpected("::RadiusDamage doesn't end with the blast's sound as expected");
		auto insertSound = CallTarget(radiusDamage + calls.front() + soundCall->Size() - 1);
		if (!insertSound)
			return std::unexpected(insertSound.error());

		auto baseEntity = platform::FindVTable(image, "CBaseEntity");
		if (!baseEntity)
			return std::unexpected(baseEntity.error());
		auto worldSpaceCenter = (*baseEntity)[WorldSpaceCenterSlot];
		auto centrePattern = Signature::Parse(WorldSpaceCenterPattern);
		if (!centrePattern || !centrePattern->MatchesStartOf({reinterpret_cast<const std::byte*>(worldSpaceCenter), 0x20}))
			return std::unexpected("CBaseEntity::WorldSpaceCenter doesn't look as expected");
		return ExplosionsSites{.radiusDamage = radiusDamage, .insertSound = *insertSound, .worldSpaceCenter = worldSpaceCenter};
	}

	std::expected<void, std::string> ExplosionsPatch::Apply(const ModuleImage& image)
	{
		auto sites = ExplosionsSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto detour = Detour::Create(reinterpret_cast<void*>(sites->radiusDamage), reinterpret_cast<void*>(&RadiusDamageHook));
		if (!detour)
			return std::unexpected(detour.error());
		auto sound = Detour::Create(reinterpret_cast<void*>(sites->insertSound), reinterpret_cast<void*>(&InsertSoundHook));
		if (!sound)
			return std::unexpected(sound.error());
		auto& state = Current();
		state.original = detour->Original<RadiusDamageFn>();
		state.originalSound = sound->Original<InsertSoundFn>();
		state.worldSpaceCenter = reinterpret_cast<WorldSpaceCenterFn>(sites->worldSpaceCenter);
		if (auto enabled = sound->Enable(); !enabled)
			return enabled;
		state.soundDetour.emplace(std::move(*sound));
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		return {};
	}
}
