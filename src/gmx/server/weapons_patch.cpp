#include "gmx/server/weapons_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/entities.h"
#include "gmx/server/entity_frame.h"
#include "gmx/server/datadesc.h"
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
		// CBasePlayer's vtable: ItemPostFrame
		constexpr int ItemPostFrameSlot = 0xE80 / 8;
		// CHL2_Player::ItemPostFrame: BaseClass::ItemPostFrame(), then the use-deny sound
		constexpr const char* Hl2ItemPostFramePattern = "40 53 48 83 EC 20 48 8B D9 E8";
		constexpr std::size_t Hl2BaseCall = 9;
		// sub_1802FF630: GetActiveWeapon() and friends through the vtable
		constexpr const char* ItemPostFramePattern =
			"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 30 48 8B 01 48 8B F9 FF 90";

		// CPhysGunControllerPoint::Simulate: copies the shadow params from the controller, then ComputeShadowControl
		constexpr const char* SimulatePattern = "48 8B C4 48 89 58 08 48 89 78 10 55 48 8D 68 B1 48 81 EC A0 00 00 00";
		constexpr const char* ComputeShadowControlCall = "FF 90 40 02 00 00";
		constexpr std::size_t SimulateSize = 0x300;
		// CWeaponPhysGun's controller, and the target position in it
		constexpr std::ptrdiff_t ControllerOffset = 0x18C0;
		constexpr std::ptrdiff_t TargetOffset = 0x1C;

		// CGrabController (+use and the gravity gun): Simulate copies m_shadow, then ComputeShadowControl
		constexpr const char* GrabSimulatePattern = "48 8B C4 48 89 70 20 41 56 48 81 EC A0 00 00 00 0F 10 41 20 48 8B F1 4D 8B F0";
		constexpr std::ptrdiff_t GrabTargetOffset = 0x20;
		// CPlayerPickupController::Use: m_grabController.UpdateObject(m_pPlayer, 12)
		constexpr int UseSlot = 0x318 / 8;
		constexpr const char* UpdateObjectCallPattern = "48 8D 8F ?? ?? ?? ?? 0F 28 D6 E8";
		constexpr std::size_t UseSize = 0x400;

		// CGMOD_Player::PlayerUse: if ((m_afButtonPressed | ...) & IN_USE)
		constexpr int PlayerUseSlot = 0xEA8 / 8;
		constexpr const char* PlayerUsePattern = "40 53 48 83 EC 60 8B 81 ?? ?? ?? ?? 48 8B D9 0B 81 ?? ?? ?? ?? 0B 81 ?? ?? ?? ?? A8 20";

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
			return reinterpret_cast<float*>(controller + TargetOffset);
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
			auto controller = weapon + ControllerOffset;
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
			return SimulateTowards(reinterpret_cast<float*>(controller + GrabTargetOffset), object,
				[&] { return Current().grabSimulate(controller, motion, object, dt, linear, angular); });
		}

		/// Works the target out from the player's eye. The gravity gun does it before the player thinks, +use after
		/// the weapons: in a frame at a far player either way
		bool UpdateObjectHook(std::byte* controller, std::byte* player, float error)
		{
			auto& state = Current();
			auto* target = reinterpret_cast<const float*>(controller + GrabTargetOffset);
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
		auto basePlayer = platform::FindVTable(image, "CBasePlayer");
		if (!basePlayer)
			return std::unexpected(basePlayer.error());
		auto hl2Player = platform::FindVTable(image, "CHL2_Player");
		if (!hl2Player)
			return std::unexpected(hl2Player.error());

		auto itemPostFrame = (*basePlayer)[ItemPostFrameSlot];
		auto pattern = Signature::Parse(ItemPostFramePattern);
		if (!pattern || !pattern->MatchesStartOf({reinterpret_cast<const std::byte*>(itemPostFrame), 0x40}))
			return std::unexpected("CBasePlayer::ItemPostFrame doesn't look as expected");

		// and HL2's override calls it first
		auto hl2 = (*hl2Player)[ItemPostFrameSlot];
		auto hl2Pattern = Signature::Parse(Hl2ItemPostFramePattern);
		if (!hl2Pattern || !hl2Pattern->MatchesStartOf({reinterpret_cast<const std::byte*>(hl2), 0x20}))
			return std::unexpected("CHL2_Player::ItemPostFrame doesn't look as expected");
		auto base = CallTarget(hl2 + Hl2BaseCall);
		if (!base || *base != itemPostFrame)
			return std::unexpected("CHL2_Player::ItemPostFrame doesn't start with CBasePlayer's");

		auto controller = platform::FindVTable(image, "CPhysGunControllerPoint");
		if (!controller)
			return std::unexpected(controller.error());
		auto simulate = (*controller)[0];
		std::span<const std::byte> simulateBytes{reinterpret_cast<const std::byte*>(simulate), SimulateSize};
		auto simulatePattern = Signature::Parse(SimulatePattern);
		auto shadowCall = Signature::Parse(ComputeShadowControlCall);
		if (!simulatePattern || !simulatePattern->MatchesStartOf(simulateBytes) || !shadowCall || shadowCall->FindAll(simulateBytes).size() != 1)
			return std::unexpected("CPhysGunControllerPoint::Simulate doesn't look as expected");

		auto activeWeapon = FindDataDescOffset(image, "m_hActiveWeapon", FieldType::Unchecked);
		if (!activeWeapon)
			return std::unexpected(std::format("CBaseCombatCharacter::m_hActiveWeapon: {}", activeWeapon.error()));

		auto grab = platform::FindVTable(image, "CGrabController");
		if (!grab)
			return std::unexpected(grab.error());
		auto grabSimulate = (*grab)[0];
		std::span<const std::byte> grabBytes{reinterpret_cast<const std::byte*>(grabSimulate), SimulateSize};
		auto grabPattern = Signature::Parse(GrabSimulatePattern);
		if (!grabPattern || !grabPattern->MatchesStartOf(grabBytes) || shadowCall->FindAll(grabBytes).size() != 1)
			return std::unexpected("CGrabController::Simulate doesn't look as expected");

		auto pickup = platform::FindVTable(image, "CPlayerPickupController");
		if (!pickup)
			return std::unexpected(pickup.error());
		auto use = (*pickup)[UseSlot];
		auto updateCall = Signature::Parse(UpdateObjectCallPattern);
		auto calls = updateCall ? updateCall->FindAll({reinterpret_cast<const std::byte*>(use), UseSize}) : std::vector<std::size_t>{};
		if (calls.size() != 1)
			return std::unexpected("CPlayerPickupController::Use doesn't update its grab controller as expected");
		auto updateObject = CallTarget(use + calls.front() + updateCall->Size() - 1);
		if (!updateObject)
			return std::unexpected(updateObject.error());

		auto gmodPlayer = platform::FindVTable(image, "CGMOD_Player");
		if (!gmodPlayer)
			return std::unexpected(gmodPlayer.error());
		auto playerUse = (*gmodPlayer)[PlayerUseSlot];
		auto usePattern = Signature::Parse(PlayerUsePattern);
		if (!usePattern || !usePattern->MatchesStartOf({reinterpret_cast<const std::byte*>(playerUse), 0x20}))
			return std::unexpected("CGMOD_Player::PlayerUse doesn't look as expected");

		return WeaponsSites{.itemPostFrame = itemPostFrame, .playerUse = playerUse, .pickupUse = use, .physgunSimulate = simulate, .controllerVTable = *controller,
			.activeWeaponOffset = *activeWeapon, .grabSimulate = grabSimulate, .updateObject = *updateObject};
	}

	std::expected<void, std::string> WeaponsPatch::Apply(const ModuleImage& image)
	{
		auto sites = WeaponsSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto detour = Detour::Create(reinterpret_cast<void*>(sites->itemPostFrame), reinterpret_cast<void*>(&ItemPostFrameHook));
		if (!detour)
			return std::unexpected(detour.error());
		auto simulate = Detour::Create(reinterpret_cast<void*>(sites->physgunSimulate), reinterpret_cast<void*>(&SimulateHook));
		if (!simulate)
			return std::unexpected(simulate.error());
		auto grab = Detour::Create(reinterpret_cast<void*>(sites->grabSimulate), reinterpret_cast<void*>(&GrabSimulateHook));
		if (!grab)
			return std::unexpected(grab.error());
		auto update = Detour::Create(reinterpret_cast<void*>(sites->updateObject), reinterpret_cast<void*>(&UpdateObjectHook));
		if (!update)
			return std::unexpected(update.error());
		auto use = Detour::Create(reinterpret_cast<void*>(sites->playerUse), reinterpret_cast<void*>(&PlayerUseHook));
		if (!use)
			return std::unexpected(use.error());
		auto pickup = Detour::Create(reinterpret_cast<void*>(sites->pickupUse), reinterpret_cast<void*>(&PickupUseHook));
		if (!pickup)
			return std::unexpected(pickup.error());
		auto& state = Current();
		state.sites = *sites;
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
