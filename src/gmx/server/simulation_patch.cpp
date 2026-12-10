#include "gmx/server/simulation_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/entities.h"
#include "gmx/server/entity_frame.h"
#include "gmx/server/simulation_sites.h"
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
		/// How far into PhysicsSimulate its move type switch is
		constexpr std::size_t PhysicsSimulateSize = 0x300;

		// what an NPC sees and goes for: players and NPCs within it are placed in its frame
		constexpr double SightReach = 8192.0;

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
		auto simulate = sites::PhysicsSimulate.Resolve(image);
		if (!simulate)
			return std::unexpected(simulate.error());
		std::span<const std::byte> simulateBytes{reinterpret_cast<const std::byte*>(simulate->Address()), PhysicsSimulateSize};
		if (auto moveTypeSwitch = sites::MoveTypeSwitch.ResolveIn(simulateBytes); !moveTypeSwitch)
			return std::unexpected(moveTypeSwitch.error());

		auto baseEntity = platform::FindVTable(image, "CBaseEntity");
		if (!baseEntity)
			return std::unexpected(baseEntity.error());
		auto dataDescSlot = sites::DataDescSlot.Get();
		if (!dataDescSlot)
			return std::unexpected(dataDescSlot.error());
		if (auto dataDesc = sites::GetDataDescMap.ResolveAt((*baseEntity)[*dataDescSlot]); !dataDesc)
			return std::unexpected(dataDesc.error());

		auto getEnemies = sites::GetEnemies.Resolve(image);
		if (!getEnemies)
			return std::unexpected(getEnemies.error());
		auto enemies = getEnemies->Capture<std::int32_t>("enemies");
		if (!enemies)
			return std::unexpected(enemies.error());

		auto damage = sites::TakeDamage.Resolve(image);
		if (!damage)
			return std::unexpected(damage.error());
		auto acceptInput = sites::AcceptInput.Resolve(image);
		if (!acceptInput)
			return std::unexpected(acceptInput.error());
		return SimulationSites{.physicsSimulate = simulate->Address(), .takeDamage = damage->Address(),
			.acceptInput = acceptInput->Address(), .dataDescSlot = *dataDescSlot, .enemiesOffset = *enemies};
	}

	std::expected<void, std::string> SimulationPatch::Apply(const ModuleImage& image)
	{
		auto found = SimulationSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto binary = ServerBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto simulate = Detour::Create(reinterpret_cast<void*>(found->physicsSimulate), reinterpret_cast<void*>(&PhysicsSimulateHook));
		if (!simulate)
			return std::unexpected(simulate.error());
		auto damage = Detour::Create(reinterpret_cast<void*>(found->takeDamage), reinterpret_cast<void*>(&TakeDamageHook));
		if (!damage)
			return std::unexpected(damage.error());
		auto& state = Current();
		state.moveTypeOffset = binary->moveTypeOffset;
		if (auto configured = StoredPositions::Configure(found->dataDescSlot, binary->absOriginOffset, found->enemiesOffset); !configured)
			return configured;
		state.originalSimulate = simulate->Original<PhysicsSimulateFn>();
		state.originalDamage = damage->Original<TakeDamageFn>();
		if (auto enabled = damage->Enable(); !enabled)
			return enabled;
		state.damageDetour.emplace(std::move(*damage));
		auto input = Detour::Create(reinterpret_cast<void*>(found->acceptInput), reinterpret_cast<void*>(&AcceptInputHook));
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
