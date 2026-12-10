#include "gmx/server/weapons_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/entities.h"
#include "gmx/server/entity_frame.h"
#include "gmx/server/datadesc.h"
#include "gmx/server/weapons_sites.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <array>
#include <bit>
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
		/// How far into the controllers' Simulate their ComputeShadowControl call is
		constexpr std::size_t SimulateSize = 0x300;
		/// And into CPlayerPickupController::Use its UpdateObject call
		constexpr std::size_t UseSize = 0x400;

		using ItemPostFrameFn = void (*)(std::byte* player);
		using SimulateFn = int (*)(std::byte* controller, void* motion, void* object, float dt, void* linear, void* angular);
		using UpdateObjectFn = bool (*)(std::byte* controller, std::byte* player, float error);
		using PickupUseFn = void (*)(std::byte* pickup, std::byte* activator, std::byte* caller, int useType, float value);

		/// A target written in a frame. Only good while the floats are still these
		struct HeldTarget
		{
			std::array<std::uint32_t, 3> bits;
			math::Vector3d position;
		};

		struct State
		{
			WeaponsSites sites;
			// the game's layout (weapons_sites.h)
			std::ptrdiff_t controllerOffset = 0;
			std::ptrdiff_t targetOffset = 0;
			std::ptrdiff_t grabTargetOffset = 0;
			std::optional<Detour> detour;
			std::optional<Detour> simulateDetour;
			std::optional<Detour> grabDetour;
			std::optional<Detour> updateDetour;
			std::optional<Detour> useDetour;
			ItemPostFrameFn originalUse = nullptr;
			std::optional<Detour> pickupDetour;
			PickupUseFn originalPickup = nullptr;
			ItemPostFrameFn original = nullptr;
			SimulateFn simulate = nullptr;
			SimulateFn grabSimulate = nullptr;
			UpdateObjectFn updateObject = nullptr;
			// by the target's address
			std::unordered_map<const float*, HeldTarget> targets;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		float* TargetOf(std::byte* controller)
		{
			return reinterpret_cast<float*>(controller + Current().targetOffset);
		}

		std::array<std::uint32_t, 3> BitsOf(const float* target)
		{
			return {std::bit_cast<std::uint32_t>(target[0]), std::bit_cast<std::uint32_t>(target[1]), std::bit_cast<std::uint32_t>(target[2])};
		}

		/// The controller of the player's active weapon, if it's a physgun
		std::byte* HeldController(const Entities& entities, std::byte* player)
		{
			auto& state = Current();
			auto weapon = entities.FromHandle(*reinterpret_cast<const std::uint32_t*>(player + state.sites.activeWeaponOffset));
			if (!weapon || !platform::DerivesFrom(weapon, "CWeaponPhysGun"))
				return nullptr;
			auto controller = weapon + state.controllerOffset;
			if (*reinterpret_cast<const std::uintptr_t* const*>(controller) != state.sites.controllerVTable)
				return nullptr;
			return controller;
		}

		/// What a frame left in a target, as world
		void Keep(const float* target, const math::Vector3d& origin)
		{
			Current().targets[target] = {BitsOf(target), origin + math::Vector3d{target[0], target[1], target[2]}};
		}

		void KeepTarget(const Entities& entities, std::byte* player, const math::Vector3d& origin)
		{
			if (auto controller = HeldController(entities, player))
				Keep(TargetOf(controller), origin);
		}

		/// Shadow control only uses the target minus the core's position
		template <class Call>
		int SimulateTowards(float* target, void* object, Call call)
		{
			auto& state = Current();
			auto objects = vphysics::DoublePhysicsObjects();
			auto found = state.targets.find(target);
			if (found == state.targets.end() || !objects)
				return call();
			if (found->second.bits != BitsOf(target))
			{
				state.targets.erase(found);
				return call();
			}

			float saved[3];
			std::memcpy(saved, target, sizeof(saved));
			target[0] = target[1] = target[2] = 0.0f;
			int result;
			{
				auto relative = objects->RelativeTo(static_cast<vphysics::GamePhysicsObject*>(object), found->second.position);
				result = call();
			}
			std::memcpy(target, saved, sizeof(saved));
			return result;
		}

		int SimulateHook(std::byte* controller, void* motion, void* object, float dt, void* linear, void* angular)
		{
			return SimulateTowards(TargetOf(controller), object,
				[&] { return Current().simulate(controller, motion, object, dt, linear, angular); });
		}

		int GrabSimulateHook(std::byte* controller, void* motion, void* object, float dt, void* linear, void* angular)
		{
			return SimulateTowards(reinterpret_cast<float*>(controller + Current().grabTargetOffset), object,
				[&] { return Current().grabSimulate(controller, motion, object, dt, linear, angular); });
		}

		/// Works the target out from the player's eye. The gravity gun does it before the player thinks, +use after
		/// the weapons: in a frame at a far player either way
		bool UpdateObjectHook(std::byte* controller, std::byte* player, float error)
		{
			auto& state = Current();
			auto* target = reinterpret_cast<const float*>(controller + state.grabTargetOffset);
			auto* active = EntityFrame::Active();
			if (active && !active->Suspended())
			{
				bool held = state.updateObject(controller, player, error);
				Keep(target, active->Origin());
				return held;
			}
			auto entities = TrackedEntities();
			if (active || !entities || !player || !entities->Origins().Tracks(entities->AbsOrigin(player)))
				return state.updateObject(controller, player, error);
			auto origin = entities->Origin(player);
			if (!vphysics::IsFar(origin))
				return state.updateObject(controller, player, error);
			EntityFrame frame(*entities, origin);
			if (!frame.Place(player))
				return state.updateObject(controller, player, error);
			bool held = state.updateObject(controller, player, error);
			Keep(target, origin);
			return held;
		}

		/// In a frame at a far player, and what it holds kept in double after
		template <class Call>
		void AtPlayer(std::byte* player, Call call)
		{
			auto entities = TrackedEntities();
			if (!entities || EntityFrame::Active() || !entities->Origins().Tracks(entities->AbsOrigin(player)))
				return call();
			auto origin = entities->Origin(player);
			if (!vphysics::IsFar(origin))
				return call();

			{
				EntityFrame frame(*entities, origin);
				if (frame.Place(player))
				{
					call();
					KeepTarget(*entities, player, origin);
					return;
				}
			}
			call();
		}

		void ItemPostFrameHook(std::byte* player)
		{
			AtPlayer(player, [&] { Current().original(player); });
		}

		/// What the player looks at and picks up
		void PlayerUseHook(std::byte* player)
		{
			AtPlayer(player, [&] { Current().originalUse(player); });
		}

		/// Holding what +use picked up, after the player thinks. Checks how far it is from where it's held too
		void PickupUseHook(std::byte* pickup, std::byte* activator, std::byte* caller, int useType, float value)
		{
			auto call = [&] { Current().originalPickup(pickup, activator, caller, useType, value); };
			if (!activator)
				return call();
			AtPlayer(activator, call);
		}
	}

	std::expected<WeaponsSites, std::string> WeaponsSites::Locate(const ModuleImage& image)
	{
		auto itemPostFrame = sites::ItemPostFrame.Resolve(image);
		if (!itemPostFrame)
			return std::unexpected(itemPostFrame.error());

		// and HL2's override calls it first
		auto hl2 = sites::Hl2ItemPostFrame.Resolve(image);
		if (!hl2)
			return std::unexpected(hl2.error());
		auto base = hl2->Capture<std::uintptr_t>("base");
		if (!base || *base != itemPostFrame->Address())
			return std::unexpected("CHL2_Player::ItemPostFrame doesn't start with CBasePlayer's");

		auto controller = platform::FindVTable(image, "CPhysGunControllerPoint");
		if (!controller)
			return std::unexpected(controller.error());
		auto simulate = sites::PhysgunSimulate.Resolve(image);
		if (!simulate)
			return std::unexpected(simulate.error());
		std::span<const std::byte> simulateBytes{reinterpret_cast<const std::byte*>(simulate->Address()), SimulateSize};
		if (!sites::ComputeShadowControlCall.ResolveIn(simulateBytes))
			return std::unexpected("CPhysGunControllerPoint::Simulate doesn't look as expected");

		auto activeWeapon = FindDataDescOffset(image, "m_hActiveWeapon", FieldType::Unchecked);
		if (!activeWeapon)
			return std::unexpected(std::format("CBaseCombatCharacter::m_hActiveWeapon: {}", activeWeapon.error()));

		auto grabSimulate = sites::GrabSimulate.Resolve(image);
		if (!grabSimulate)
			return std::unexpected(grabSimulate.error());
		std::span<const std::byte> grabBytes{reinterpret_cast<const std::byte*>(grabSimulate->Address()), SimulateSize};
		if (!sites::ComputeShadowControlCall.ResolveIn(grabBytes))
			return std::unexpected("CGrabController::Simulate doesn't look as expected");

		auto use = sites::PickupUse.Resolve(image);
		if (!use)
			return std::unexpected(use.error());
		auto updateCall = sites::UpdateObjectCall.ResolveIn({reinterpret_cast<const std::byte*>(use->Address()), UseSize});
		if (!updateCall)
			return std::unexpected("CPlayerPickupController::Use doesn't update its grab controller as expected");
		auto updateObject = updateCall->Capture<std::uintptr_t>("updateObject");
		if (!updateObject)
			return std::unexpected(updateObject.error());

		auto playerUse = sites::PlayerUse.Resolve(image);
		if (!playerUse)
			return std::unexpected(playerUse.error());

		return WeaponsSites{.itemPostFrame = itemPostFrame->Address(), .playerUse = playerUse->Address(), .pickupUse = use->Address(),
			.physgunSimulate = simulate->Address(), .controllerVTable = *controller, .activeWeaponOffset = *activeWeapon,
			.grabSimulate = grabSimulate->Address(), .updateObject = *updateObject};
	}

	std::expected<void, std::string> WeaponsPatch::Apply(const ModuleImage& image)
	{
		auto found = WeaponsSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto controllerOffset = sites::ControllerOffset.Get();
		auto targetOffset = sites::TargetOffset.Get();
		auto grabTargetOffset = sites::GrabTargetOffset.Get();
		if (!controllerOffset || !targetOffset || !grabTargetOffset)
			return std::unexpected(!controllerOffset ? controllerOffset.error() : !targetOffset ? targetOffset.error() : grabTargetOffset.error());
		auto detour = Detour::Create(reinterpret_cast<void*>(found->itemPostFrame), reinterpret_cast<void*>(&ItemPostFrameHook));
		if (!detour)
			return std::unexpected(detour.error());
		auto simulate = Detour::Create(reinterpret_cast<void*>(found->physgunSimulate), reinterpret_cast<void*>(&SimulateHook));
		if (!simulate)
			return std::unexpected(simulate.error());
		auto grab = Detour::Create(reinterpret_cast<void*>(found->grabSimulate), reinterpret_cast<void*>(&GrabSimulateHook));
		if (!grab)
			return std::unexpected(grab.error());
		auto update = Detour::Create(reinterpret_cast<void*>(found->updateObject), reinterpret_cast<void*>(&UpdateObjectHook));
		if (!update)
			return std::unexpected(update.error());
		auto use = Detour::Create(reinterpret_cast<void*>(found->playerUse), reinterpret_cast<void*>(&PlayerUseHook));
		if (!use)
			return std::unexpected(use.error());
		auto pickup = Detour::Create(reinterpret_cast<void*>(found->pickupUse), reinterpret_cast<void*>(&PickupUseHook));
		if (!pickup)
			return std::unexpected(pickup.error());
		auto& state = Current();
		state.sites = *found;
		state.controllerOffset = *controllerOffset;
		state.targetOffset = *targetOffset;
		state.grabTargetOffset = *grabTargetOffset;
		state.originalUse = use->Original<ItemPostFrameFn>();
		state.originalPickup = pickup->Original<PickupUseFn>();
		state.original = detour->Original<ItemPostFrameFn>();
		state.simulate = simulate->Original<SimulateFn>();
		state.grabSimulate = grab->Original<SimulateFn>();
		state.updateObject = update->Original<UpdateObjectFn>();
		if (auto enabled = simulate->Enable(); !enabled)
			return enabled;
		state.simulateDetour.emplace(std::move(*simulate));
		if (auto enabled = grab->Enable(); !enabled)
			return enabled;
		state.grabDetour.emplace(std::move(*grab));
		if (auto enabled = update->Enable(); !enabled)
			return enabled;
		state.updateDetour.emplace(std::move(*update));
		if (auto enabled = use->Enable(); !enabled)
			return enabled;
		state.useDetour.emplace(std::move(*use));
		if (auto enabled = pickup->Enable(); !enabled)
			return enabled;
		state.pickupDetour.emplace(std::move(*pickup));
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		return {};
	}
}
