#include "gmx/vphysics/shadow_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/ivp.h"
#include "gmx/vphysics/position_patch.h"

#include <cmath>
#include <format>
#include <limits>
#include <optional>

namespace gmx::vphysics
{
	namespace
	{
		// sub_1800208E0 in 2026.09.17: the old target (+8) and rotation (+0x28) kept, then the new one converted
		constexpr const char* UpdatePattern =
			"48 89 5C 24 08 57 48 83 EC 60 F3 0F 10 52 04 48 8B F9 F3 0F 10 05 ?? ?? ?? ?? F3 0F 59 02 0F 29 74 24 50 "
			"0F 10 71 18 0F 5A C0 0F 29 7C 24 40 0F 10 79 08 44 0F 29 44 24 30 44 0F 10 41 38 44 0F 29 4C 24 20 "
			"44 0F 10 49 28 F2 0F 11 41 08";
		// ...and its end: m_pObject->Wake()
		constexpr const char* WakePattern = "48 8B 8F B8 00 00 00 48 8B 01 FF 90 C0 00 00 00";
		constexpr std::size_t UpdateReach = 0x200;

		// CShadowController
		constexpr std::ptrdiff_t TargetPosition = 0x8;
		constexpr std::ptrdiff_t Object = 0xB8;
		// IPhysicsObject::Wake
		constexpr std::ptrdiff_t WakeSlot = 0xC0;

		// sub_180020640: the target converted through float metres, compared with the old one, and only then taken
		constexpr const char* PlayerUpdatePattern =
			"48 8B C4 48 89 58 18 48 89 68 20 57 48 83 EC 70 0F 29 70 E8 0F 28 E3 0F 29 78 D8 0F 57 DB 44 0F 29 40 C8 "
			"0F 57 F6 F3 44 0F 10 05 ?? ?? ?? ?? 49 8B F8 44 0F 29 48 B8 41 0F 28 C0 F3 0F 59 02";
		// ...and the target in the ground's space: m_pGround's core matrix vimult4(target, groundPosition)
		constexpr const char* GroundSpacePattern =
			"48 8B 40 10 4C 8D 43 78 48 8D 53 50 48 8B 88 E8 00 00 00 48 81 C1 90 00 00 00 E8";
		constexpr std::size_t GroundSpaceCall = 26;
		constexpr std::size_t PlayerUpdateReach = 0x280;

		// CPlayerController
		constexpr std::ptrdiff_t PlayerObject = 0x10;
		constexpr std::ptrdiff_t PlayerGround = 0x28;
		constexpr std::ptrdiff_t PlayerSecondsToArrival = 0x40;
		constexpr std::ptrdiff_t PlayerTarget = 0x50;
		constexpr std::ptrdiff_t PlayerGroundPosition = 0x78;
		// CPhysicsObject's IVP object, its core, the core's matrix
		constexpr std::ptrdiff_t ObjectIvp = 0x10;
		constexpr std::ptrdiff_t IvpCore = 0xE8;
		constexpr std::ptrdiff_t CoreMatrix = 0x90;

		using UpdateFn = void (*)(std::byte* controller, const float* position, const float* angles, float secondsToArrival);
		using PlayerUpdateFn = void (*)(std::byte* controller, const float* position, const float* velocity, float secondsToArrival,
			bool onGround, void* ground);
		using ToGroundSpaceFn = void (*)(const void* matrix, const IvpPoint* world, IvpPoint* local);
		using WakeFn = void (*)(void* object);

		struct State
		{
			std::optional<Detour> detour;
			std::optional<Detour> playerDetour;
			UpdateFn original = nullptr;
			PlayerUpdateFn originalPlayer = nullptr;
			ToGroundSpaceFn toGroundSpace = nullptr;
		};

		std::optional<math::Vector3d> TargetOf(GamePhysicsObject* object, const float* position)
		{
			auto target = engine::RegisteredPoint(position);
			if (!target)
				target = EntityOriginBehind(object, {position[0], position[1], position[2]});
			if (!target && engine::FrameOrigin())
				target = engine::DoublePoint(position);
			return target;
		}

		State& Current()
		{
			static State state;
			return state;
		}

		void UpdateHook(std::byte* controller, const float* position, const float* angles, float secondsToArrival)
		{
			auto& state = Current();
			state.original(controller, position, angles, secondsToArrival);

			auto object = ReadAt<GamePhysicsObject*>(reinterpret_cast<std::uintptr_t>(controller + Object));
			auto target = TargetOf(object, position);
			if (!target || !IsFar(*target))
				return;

			auto* stored = reinterpret_cast<IvpPoint*>(controller + TargetPosition);
			auto ivp = ToIvpPosition(*target);
			bool moved = stored->x != ivp.x || stored->y != ivp.y || stored->z != ivp.z;
			stored->x = ivp.x;
			stored->y = ivp.y;
			stored->z = ivp.z;

			// the float can stay put while the double moves on
			if (moved && object)
			{
				auto vtable = ReadAt<const std::uintptr_t*>(reinterpret_cast<std::uintptr_t>(object));
				reinterpret_cast<WakeFn>(ReadAt<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(vtable) + WakeSlot))(object);
			}
		}
	}

	namespace
	{
		/// What stock makes of a float target
		IvpPoint StockIvpPosition(const float* position)
		{
			constexpr float Scale = static_cast<float>(MetresPerInch);
			return {.x = position[0] * Scale, .y = -(position[2] * Scale), .z = position[1] * Scale};
		}

		void PlayerUpdateHook(std::byte* controller, const float* position, const float* velocity, float secondsToArrival, bool onGround,
			void* ground)
		{
			auto& state = Current();
			auto object = ReadAt<GamePhysicsObject*>(reinterpret_cast<std::uintptr_t>(controller + PlayerObject));
			auto target = TargetOf(object, position);
			if (!target || !IsFar(*target))
				return state.originalPlayer(controller, position, velocity, secondsToArrival, onGround, ground);

			auto* stored = reinterpret_cast<IvpPoint*>(controller + PlayerTarget);
			auto ivp = ToIvpPosition(*target);
			bool moved = stored->x != ivp.x || stored->y != ivp.y || stored->z != ivp.z;
			// stock only takes the target, wakes and finds the ground when it moved from the one it has
			*stored = StockIvpPosition(position);
			if (moved)
				stored->x += 1.0;

			// untouched unless stock took it
			auto* seconds = reinterpret_cast<float*>(controller + PlayerSecondsToArrival);
			float before = *seconds;
			*seconds = std::numeric_limits<float>::quiet_NaN();
			state.originalPlayer(controller, position, velocity, secondsToArrival, onGround, ground);
			bool taken = !std::isnan(*seconds);
			if (!taken)
				*seconds = before;

			*stored = ivp;
			auto standing = ReadAt<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(controller + PlayerGround));
			if (taken && standing)
			{
				auto core = ReadAt<std::uintptr_t>(ReadAt<std::uintptr_t>(standing + ObjectIvp) + IvpCore);
				state.toGroundSpace(reinterpret_cast<const void*>(core + CoreMatrix), stored,
					reinterpret_cast<IvpPoint*>(controller + PlayerGroundPosition));
			}
		}
	}

	std::expected<ShadowSites, std::string> ShadowSites::Locate(const ModuleImage& image)
	{
		auto signature = Signature::Parse(UpdatePattern);
		auto wake = Signature::Parse(WakePattern);
		if (!signature || !wake)
			return std::unexpected("shadow signatures don't parse");
		auto offset = signature->FindUnique(image.code);
		if (!offset)
			return std::unexpected(std::format("CShadowController::Update: {}", offset.error()));
		auto update = reinterpret_cast<std::uintptr_t>(image.code.data()) + *offset;
		if (auto found = wake->FindUnique({reinterpret_cast<const std::byte*>(update), UpdateReach}); !found)
			return std::unexpected(std::format("CShadowController::Update's wake: {}", found.error()));

		auto player = Signature::Parse(PlayerUpdatePattern);
		auto groundSpace = Signature::Parse(GroundSpacePattern);
		if (!player || !groundSpace)
			return std::unexpected("player controller signatures don't parse");
		auto playerOffset = player->FindUnique(image.code);
		if (!playerOffset)
			return std::unexpected(std::format("CPlayerController::Update: {}", playerOffset.error()));
		auto playerUpdate = reinterpret_cast<std::uintptr_t>(image.code.data()) + *playerOffset;
		auto groundAt = groundSpace->FindUnique({reinterpret_cast<const std::byte*>(playerUpdate), PlayerUpdateReach});
		if (!groundAt)
			return std::unexpected(std::format("CPlayerController::Update's ground: {}", groundAt.error()));
		auto toGroundSpace = CallTarget(playerUpdate + *groundAt + GroundSpaceCall);
		if (!toGroundSpace)
			return std::unexpected(toGroundSpace.error());
		return ShadowSites{.update = update, .playerUpdate = playerUpdate, .toGroundSpace = *toGroundSpace};
	}

	std::expected<void, std::string> ShadowPatch::Apply(const ModuleImage& image)
	{
		auto sites = ShadowSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(sites->update), reinterpret_cast<void*>(&UpdateHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto playerDetour = Detour::Create(reinterpret_cast<void*>(sites->playerUpdate), reinterpret_cast<void*>(&PlayerUpdateHook));
		if (!playerDetour)
			return std::unexpected(playerDetour.error());

		auto& state = Current();
		state.original = detour->Original<UpdateFn>();
		state.originalPlayer = playerDetour->Original<PlayerUpdateFn>();
		state.toGroundSpace = reinterpret_cast<ToGroundSpaceFn>(sites->toGroundSpace);
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		if (auto enabled = playerDetour->Enable(); !enabled)
			return enabled;
		state.playerDetour.emplace(std::move(*playerDetour));
		return {};
	}
}
