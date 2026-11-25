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
#include <unordered_map>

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

		using ItemPostFrameFn = void (*)(std::byte* player);
		using SimulateFn = int (*)(std::byte* controller, void* motion, void* object, float dt, void* linear, void* angular);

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
			ItemPostFrameFn original = nullptr;
			SimulateFn simulate = nullptr;
			std::unordered_map<const std::byte*, HeldTarget> targets;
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

		/// Keeps what the frame left in the controller as world
		void KeepTarget(const Entities& entities, std::byte* player, const math::Vector3d& origin)
		{
			auto controller = HeldController(entities, player);
			if (!controller)
				return;
			const float* target = TargetOf(controller);
			Current().targets[controller] = {BitsOf(target), origin + math::Vector3d{target[0], target[1], target[2]}};
		}

		int SimulateHook(std::byte* controller, void* motion, void* object, float dt, void* linear, void* angular)
		{
			auto& state = Current();
			auto objects = vphysics::DoublePhysicsObjects();
			auto found = state.targets.find(controller);
			if (found == state.targets.end() || !objects)
				return state.simulate(controller, motion, object, dt, linear, angular);
			float* target = TargetOf(controller);
			if (found->second.bits != BitsOf(target))
			{
				state.targets.erase(found);
				return state.simulate(controller, motion, object, dt, linear, angular);
			}

			// shadow control only uses the target minus the core's position
			float saved[3];
			std::memcpy(saved, target, sizeof(saved));
			target[0] = target[1] = target[2] = 0.0f;
			int result;
			{
				auto relative = objects->RelativeTo(static_cast<vphysics::GamePhysicsObject*>(object), found->second.position);
				result = state.simulate(controller, motion, object, dt, linear, angular);
			}
			std::memcpy(target, saved, sizeof(saved));
			return result;
		}

		void ItemPostFrameHook(std::byte* player)
		{
			auto& state = Current();
			auto entities = TrackedEntities();
			if (!entities || EntityFrame::Active() || !entities->Origins().Tracks(entities->AbsOrigin(player)))
				return state.original(player);
			auto origin = entities->Origin(player);
			if (!vphysics::IsFar(origin))
				return state.original(player);

			{
				EntityFrame frame(*entities, origin);
				if (frame.Place(player))
				{
					state.original(player);
					KeepTarget(*entities, player, origin);
					return;
				}
			}
			state.original(player);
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

		return WeaponsSites{.itemPostFrame = itemPostFrame, .physgunSimulate = simulate, .controllerVTable = *controller,
			.activeWeaponOffset = *activeWeapon};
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
		auto& state = Current();
		state.sites = *sites;
		state.original = detour->Original<ItemPostFrameFn>();
		state.simulate = simulate->Original<SimulateFn>();
		if (auto enabled = simulate->Enable(); !enabled)
			return enabled;
		state.simulateDetour.emplace(std::move(*simulate));
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		return {};
	}
}
