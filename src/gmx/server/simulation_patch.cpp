#include "gmx/server/simulation_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/entities.h"
#include "gmx/server/entity_frame.h"
#include "gmx/server/stored_positions.h"
#include "gmx/vphysics/constraint_frames.h"

#include <cstring>
#include <format>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace gmx::server
{
	namespace
	{
		// CBaseEntity's vtable: PhysicsSimulate
		constexpr int PhysicsSimulateSlot = 0x350 / 8;
		// CBaseEntity::AcceptInput, which runs an input from the entity's datadesc
		constexpr int AcceptInputSlot = 36;
		constexpr const char* AcceptInputPattern =
			"48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 20 4C 89 44 24 18 55 41 54 41 55 41 56 41 57 48 8D AC 24 70 FF FF FF";
		// skips an entity already simulated this tick, then its move parent first
		constexpr const char* PhysicsSimulatePattern =
			"4C 8B DC 49 89 5B 20 55 48 8B EC 48 81 EC 80 00 00 00 48 8B 05 ?? ?? ?? ?? 48 8B D9 8B 48 20 39 8B 88 01 00 00";
		// switch (GetMoveType())
		constexpr const char* MoveTypeSwitchPattern = "44 0F B6 83 ?? ?? ?? ?? 41 83 F8 0B";
		constexpr std::size_t PhysicsSimulateSize = 0x300;

		// CBaseEntity's vtable: GetDataDescMap, `lea rax, map` then `ret`
		constexpr int DataDescSlot = 11;
		constexpr const char* DataDescPattern = "48 8D 05 ?? ?? ?? ?? C3";

		// CAI_BaseNPC's vtable: GetEnemies, `mov rax, [rcx + m_pEnemies]` then `ret`
		constexpr int GetEnemiesSlot = 0x11B8 / 8;
		constexpr const char* GetEnemiesPattern = "48 8B 81 ?? ?? ?? ?? C3";

		// what an NPC sees and goes for: players and NPCs within it are placed in its frame
		constexpr double SightReach = 8192.0;

		// if (!g_pGameRules) return; g_pGameRules->Damage_NoPhysicsForce(info.GetDamageType())
		constexpr const char* TakeDamagePattern =
			"48 89 5C 24 10 48 89 7C 24 18 55 48 8D 6C 24 F0 48 81 EC 10 01 00 00 48 8B F9 48 8B DA 48 8B 0D ?? ?? ?? ?? "
			"48 85 C9 0F 84 ?? ?? ?? ?? 48 8B 01 8B 52 3C FF 90 A8 00 00 00 84 C0";

		enum MoveType : std::uint8_t
		{
			MoveTypeStep = 3,
			MoveTypeFly = 4,
			MoveTypeFlyGravity = 5,
			MoveTypeVPhysics = 6,
			MoveTypeNoclip = 8,
			MoveTypeCustom = 11,
		};

		using PhysicsSimulateFn = void (*)(std::byte* entity);
		using TakeDamageFn = int (*)(std::byte* entity, const void* info);
		/// variant_t goes by address
		using AcceptInputFn = bool (*)(std::byte* entity, const char* input, void* activator, void* caller, void* value, int outputId);

		struct State
		{
			std::ptrdiff_t moveTypeOffset = 0;
			std::optional<Detour> simulateDetour;
			std::optional<Detour> damageDetour;
			PhysicsSimulateFn originalSimulate = nullptr;
			TakeDamageFn originalDamage = nullptr;
			std::optional<Detour> inputDetour;
			AcceptInputFn originalInput = nullptr;
			// by vtable
			std::unordered_map<const void*, bool> moves;
			std::unordered_map<const void*, bool> grenades;
			std::unordered_map<const void*, bool> actors;
			std::unordered_map<const void*, bool> sounds;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		template <class Test>
		bool ByClass(std::unordered_map<const void*, bool>& cache, std::byte* entity, Test test)
		{
			auto* vtable = *reinterpret_cast<const void* const*>(entity);
			auto found = cache.find(vtable);
			if (found != cache.end())
				return found->second;
			bool verdict = test();
			cache.emplace(vtable, verdict);
			return verdict;
		}

		bool Framed(std::byte* entity)
		{
			auto& state = Current();
			switch (static_cast<std::uint8_t>(entity[state.moveTypeOffset]))
			{
			case MoveTypeStep:
			case MoveTypeFly:
			case MoveTypeFlyGravity:
			case MoveTypeNoclip:
			case MoveTypeCustom:
				return ByClass(state.moves, entity, [&] { return !platform::DerivesFrom(entity, "CBasePlayer"); });
			case MoveTypeVPhysics:
				return ByClass(state.grenades, entity, [&] { return platform::DerivesFrom(entity, "CBaseGrenade"); });
			default:
				return false;
			}
		}

		/// Players, NPCs and nextbots: what AI looks at. And the sound entity: what it listens to, its sounds kept as stored
		/// positions
		bool IsActor(std::byte* entity)
		{
			return ByClass(Current().actors, entity, [&] {
				return platform::DerivesFrom(entity, "CBasePlayer") || platform::DerivesFrom(entity, "CAI_BaseNPC") ||
					platform::DerivesFrom(entity, "NextBotCombatCharacter") || platform::DerivesFrom(entity, "CSoundEnt");
			});
		}

		bool IsSoundEnt(std::byte* entity)
		{
			return ByClass(Current().sounds, entity, [&] { return platform::DerivesFrom(entity, "CSoundEnt"); });
		}

		void PlaceActorsAround(EntityFrame& frame, Entities& entities, std::byte* npc, const math::Vector3d& origin)
		{
			std::vector<std::byte*> near;
			entities.ForEach([&](std::byte* entity) {
				if (entity == npc || !IsActor(entity) || !entities.Origins().Tracks(entities.AbsOrigin(entity)))
					return;
				auto offset = entities.Origin(entity) - origin;
				if (offset.x * offset.x + offset.y * offset.y + offset.z * offset.z <= SightReach * SightReach ||
					IsSoundEnt(entity))
					near.push_back(entity);
			});
			for (auto* entity : near)
				frame.Place(entity);
		}

		void PhysicsSimulateHook(std::byte* entity)
		{
			auto& state = Current();
			auto entities = TrackedEntities();
			if (!entities || EntityFrame::Active() || !Framed(entity) || entities->HasParent(entity) ||
				!entities->Origins().Tracks(entities->AbsOrigin(entity)))
				return state.originalSimulate(entity);
			auto origin = entities->Origin(entity);
			if (!vphysics::IsFar(origin))
				return state.originalSimulate(entity);

			EntityFrame frame(*entities, origin);
			frame.Place(entity);
			if (IsActor(entity))
				PlaceActorsAround(frame, *entities, entity, origin);
			state.originalSimulate(entity);
		}

		/// What an input does (an env_explosion's blast, a spark) is worked out from the entity's floats too
		bool AcceptInputHook(std::byte* entity, const char* input, void* activator, void* caller, void* value, int outputId)
		{
			auto& state = Current();
			auto call = [&] { return state.originalInput(entity, input, activator, caller, value, outputId); };
			auto* active = EntityFrame::Active();
			if (active && !active->Suspended())
			{
				active->Place(entity);
				return call();
			}
			auto entities = TrackedEntities();
			if (!entities || active || entities->HasParent(entity) || !entities->Origins().Tracks(entities->AbsOrigin(entity)))
				return call();
			auto origin = entities->Origin(entity);
			if (!vphysics::IsFar(origin))
				return call();
			EntityFrame frame(*entities, origin);
			frame.Place(entity);
			return call();
		}

		int TakeDamageHook(std::byte* entity, const void* info)
		{
			auto& state = Current();
			auto* active = EntityFrame::Active();
			if (active && !active->Suspended() && entity)
				active->Place(entity);
			return state.originalDamage(entity, info);
		}
	}

	std::expected<SimulationSites, std::string> SimulationSites::Locate(const ModuleImage& image)
	{
		auto baseEntity = platform::FindVTable(image, "CBaseEntity");
		if (!baseEntity)
			return std::unexpected(baseEntity.error());
		auto simulate = (*baseEntity)[PhysicsSimulateSlot];
		std::span<const std::byte> simulateBytes{reinterpret_cast<const std::byte*>(simulate), PhysicsSimulateSize};
		auto simulatePattern = Signature::Parse(PhysicsSimulatePattern);
		auto moveTypeSwitch = Signature::Parse(MoveTypeSwitchPattern);
		if (!simulatePattern || !moveTypeSwitch || !simulatePattern->MatchesStartOf(simulateBytes) ||
			moveTypeSwitch->FindAll(simulateBytes).size() != 1)
			return std::unexpected("CBaseEntity::PhysicsSimulate doesn't look as expected");

		auto dataDesc = (*baseEntity)[DataDescSlot];
		auto dataDescPattern = Signature::Parse(DataDescPattern);
		if (!dataDescPattern || !dataDescPattern->MatchesStartOf({reinterpret_cast<const std::byte*>(dataDesc), 8}))
			return std::unexpected("CBaseEntity::GetDataDescMap doesn't look as expected");

		auto npc = platform::FindVTable(image, "CAI_BaseNPC");
		if (!npc)
			return std::unexpected(npc.error());
		auto getEnemies = (*npc)[GetEnemiesSlot];
		auto enemiesPattern = Signature::Parse(GetEnemiesPattern);
		if (!enemiesPattern || !enemiesPattern->MatchesStartOf({reinterpret_cast<const std::byte*>(getEnemies), 8}))
			return std::unexpected("CAI_BaseNPC::GetEnemies doesn't look as expected");
		std::int32_t enemies;
		std::memcpy(&enemies, reinterpret_cast<const std::byte*>(getEnemies) + 3, sizeof(enemies));

		auto damagePattern = Signature::Parse(TakeDamagePattern);
		if (!damagePattern)
			return std::unexpected(damagePattern.error());
		auto damage = damagePattern->FindUnique(image.code);
		if (!damage)
			return std::unexpected(std::format("CBaseEntity::TakeDamage: {}", damage.error()));
		auto acceptInput = (*baseEntity)[AcceptInputSlot];
		auto inputPattern = Signature::Parse(AcceptInputPattern);
		if (!inputPattern || !inputPattern->MatchesStartOf({reinterpret_cast<const std::byte*>(acceptInput), 0x40}))
			return std::unexpected("CBaseEntity::AcceptInput doesn't look as expected");
		return SimulationSites{.physicsSimulate = simulate, .takeDamage = reinterpret_cast<std::uintptr_t>(image.code.data()) + *damage,
			.acceptInput = acceptInput, .enemiesOffset = enemies};
	}

	std::expected<void, std::string> SimulationPatch::Apply(const ModuleImage& image)
	{
		auto sites = SimulationSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto binary = ServerBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto simulate = Detour::Create(reinterpret_cast<void*>(sites->physicsSimulate), reinterpret_cast<void*>(&PhysicsSimulateHook));
		if (!simulate)
			return std::unexpected(simulate.error());
		auto damage = Detour::Create(reinterpret_cast<void*>(sites->takeDamage), reinterpret_cast<void*>(&TakeDamageHook));
		if (!damage)
			return std::unexpected(damage.error());
		auto& state = Current();
		state.moveTypeOffset = binary->moveTypeOffset;
		StoredPositions::Configure(DataDescSlot, binary->absOriginOffset, sites->enemiesOffset);
		state.originalSimulate = simulate->Original<PhysicsSimulateFn>();
		state.originalDamage = damage->Original<TakeDamageFn>();
		if (auto enabled = damage->Enable(); !enabled)
			return enabled;
		state.damageDetour.emplace(std::move(*damage));
		auto input = Detour::Create(reinterpret_cast<void*>(sites->acceptInput), reinterpret_cast<void*>(&AcceptInputHook));
		if (!input)
			return std::unexpected(input.error());
		state.originalInput = input->Original<AcceptInputFn>();
		if (auto enabled = input->Enable(); !enabled)
			return enabled;
		state.inputDetour.emplace(std::move(*input));
		if (auto enabled = simulate->Enable(); !enabled)
			return enabled;
		state.simulateDetour.emplace(std::move(*simulate));
		return {};
	}
}
