#include "gmx/vphysics/shadow_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/vphysics/client_world.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/ivp.h"
#include "gmx/vphysics/ivp_sites.h"
#include "gmx/vphysics/position_patch.h"
#include "gmx/vphysics/shadow_sites.h"

#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <type_traits>

namespace gmx::vphysics
{
	namespace
	{
		constexpr std::size_t UpdateReach = 0x200;
		constexpr std::size_t PlayerUpdateReach = 0x280;

		/// The controllers' and objects' fields the hooks read, from sites::
		struct Layout
		{
			std::ptrdiff_t targetPosition = 0;
			std::ptrdiff_t object = 0;
			std::ptrdiff_t wakeSlot = 0;
			std::ptrdiff_t playerObject = 0;
			std::ptrdiff_t playerGround = 0;
			std::ptrdiff_t playerSecondsToArrival = 0;
			std::ptrdiff_t playerTarget = 0;
			std::ptrdiff_t playerGroundPosition = 0;
			std::ptrdiff_t objectIvp = 0;
			std::ptrdiff_t ivpCore = 0;
			std::ptrdiff_t coreMatrix = 0;
		};

		std::expected<Layout, std::string> LoadLayout()
		{
			std::optional<std::string> error;
			auto get = [&](const auto& value) {
				auto got = value.Get();
				if (!got && !error)
					error = got.error();
				return got ? *got : std::remove_cvref_t<decltype(*got)>{};
			};
			Layout layout{
				.targetPosition = get(sites::ShadowTargetPosition),
				.object = get(sites::ShadowObject),
				.wakeSlot = get(sites::WakeSlot),
				.playerObject = get(sites::PlayerObject),
				.playerGround = get(sites::PlayerGround),
				.playerSecondsToArrival = get(sites::PlayerSecondsToArrival),
				.playerTarget = get(sites::PlayerTarget),
				.playerGroundPosition = get(sites::PlayerGroundPosition),
				.objectIvp = get(sites::PhysicsObjectIvp),
				.ivpCore = get(sites::IvpObjectCore),
				.coreMatrix = get(sites::IvpCoreMatrix),
			};
			if (error)
				return std::unexpected(*error);
			return layout;
		}

		using UpdateFn = void (*)(std::byte* controller, const float* position, const float* angles, float secondsToArrival);
		using PlayerUpdateFn = void (*)(std::byte* controller, const float* position, const float* velocity, float secondsToArrival,
			bool onGround, void* ground);
		/// IVP_U_Matrix::vimult4(const IVP_U_Point*, IVP_U_Float_Point*): the result is floats
		using ToGroundSpaceFn = void (*)(const void* matrix, const IvpPoint* world, float* local);
		using WakeFn = void (*)(void* object);

		struct State
		{
			std::optional<Detour> detour;
			std::optional<Detour> playerDetour;
			UpdateFn original = nullptr;
			PlayerUpdateFn originalPlayer = nullptr;
			ToGroundSpaceFn toGroundSpace = nullptr;
			Layout layout;
		};

		/// The target in the world, and whether stock's float can't stand for it: a client's object's is relative to the
		/// client frame
		struct Target
		{
			math::Vector3d position;
			bool always = false;
		};

		std::optional<Target> TargetOf(GamePhysicsObject* object, const float* position)
		{
			if (auto frame = ClientObjectFrame(object))
				return Target{*frame + math::Vector3d{position[0], position[1], position[2]}, true};
			auto target = engine::RegisteredPoint(position);
			if (!target)
				target = EntityOriginBehind(object, {position[0], position[1], position[2]});
			if (!target && engine::ThreadFrame())
				target = engine::DoublePoint(position);
			if (!target)
				return std::nullopt;
			return Target{*target};
		}

		State& Current()
		{
			static State state;
			return state;
		}

		void UpdateHook(std::byte* controller, const float* position, const float* angles, float secondsToArrival)
		{
			auto& state = Current();
			const auto& layout = state.layout;
			state.original(controller, position, angles, secondsToArrival);

			auto object = ReadAt<GamePhysicsObject*>(reinterpret_cast<std::uintptr_t>(controller + layout.object));
			auto target = TargetOf(object, position);
			if (!target || (!target->always && !IsFar(target->position)))
				return;

			// the controller's points aren't always 16-aligned, as IvpPoint says: copied, not dereferenced
			auto* stored = controller + layout.targetPosition;
			auto ivp = ToIvpPosition(target->position);
			double was[3];
			std::memcpy(was, stored, sizeof(was));
			bool moved = was[0] != ivp.x || was[1] != ivp.y || was[2] != ivp.z;
			const double now[3] = {ivp.x, ivp.y, ivp.z};
			std::memcpy(stored, now, sizeof(now));

			// the float can stay put while the double moves on
			if (moved && object)
			{
				auto vtable = ReadAt<const std::uintptr_t*>(reinterpret_cast<std::uintptr_t>(object));
				reinterpret_cast<WakeFn>(ReadAt<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(vtable) + layout.wakeSlot))(object);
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
			const auto& layout = state.layout;
			auto object = ReadAt<GamePhysicsObject*>(reinterpret_cast<std::uintptr_t>(controller + layout.playerObject));
			auto target = TargetOf(object, position);
			if (!target || (!target->always && !IsFar(target->position)))
				return state.originalPlayer(controller, position, velocity, secondsToArrival, onGround, ground);

			auto* stored = controller + layout.playerTarget;
			auto ivp = ToIvpPosition(target->position);
			IvpPoint was;
			std::memcpy(&was, stored, sizeof(was));
			bool moved = was.x != ivp.x || was.y != ivp.y || was.z != ivp.z;
			// stock only takes the target, wakes and finds the ground when it moved from the one it has
			auto stock = StockIvpPosition(position);
			if (moved)
				stock.x += 1.0;
			std::memcpy(stored, &stock, sizeof(stock));

			// untouched unless stock took it
			auto* seconds = reinterpret_cast<float*>(controller + layout.playerSecondsToArrival);
			float before = *seconds;
			*seconds = std::numeric_limits<float>::quiet_NaN();
			state.originalPlayer(controller, position, velocity, secondsToArrival, onGround, ground);
			bool taken = !std::isnan(*seconds);
			if (!taken)
				*seconds = before;

			std::memcpy(stored, &ivp, sizeof(ivp));
			auto standing = ReadAt<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(controller + layout.playerGround));
			if (taken && standing)
			{
				auto core = ReadAt<std::uintptr_t>(ReadAt<std::uintptr_t>(standing + layout.objectIvp) + layout.ivpCore);
				// IVP_U_Float_Point: three floats and its hesse, nothing past m_groundPosition
				float local[4] = {};
				state.toGroundSpace(reinterpret_cast<const void*>(core + layout.coreMatrix), &ivp, local);
				std::memcpy(controller + layout.playerGroundPosition, local, 3 * sizeof(float));
			}
		}
	}

	std::expected<ShadowSites, std::string> ShadowSites::Locate(const ModuleImage& image)
	{
		auto update = sites::ShadowUpdate.Resolve(image);
		if (!update)
			return std::unexpected(update.error());
		if (auto wake = sites::ShadowUpdateWake.ResolveIn({reinterpret_cast<const std::byte*>(update->Address()), UpdateReach}); !wake)
			return std::unexpected(wake.error());

		auto playerUpdate = sites::PlayerUpdate.Resolve(image);
		if (!playerUpdate)
			return std::unexpected(playerUpdate.error());
		auto ground = sites::PlayerGroundSpace.ResolveIn({reinterpret_cast<const std::byte*>(playerUpdate->Address()), PlayerUpdateReach});
		if (!ground)
			return std::unexpected(ground.error());
		auto toGroundSpace = ground->Capture<std::uintptr_t>("toGroundSpace");
		if (!toGroundSpace)
			return std::unexpected(toGroundSpace.error());
		return ShadowSites{.update = update->Address(), .playerUpdate = playerUpdate->Address(), .toGroundSpace = *toGroundSpace};
	}

	std::expected<void, std::string> ShadowPatch::Apply(const ModuleImage& image)
	{
		auto found = ShadowSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto layout = LoadLayout();
		if (!layout)
			return std::unexpected(layout.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(found->update), reinterpret_cast<void*>(&UpdateHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto playerDetour = Detour::Create(reinterpret_cast<void*>(found->playerUpdate), reinterpret_cast<void*>(&PlayerUpdateHook));
		if (!playerDetour)
			return std::unexpected(playerDetour.error());

		auto& state = Current();
		state.original = detour->Original<UpdateFn>();
		state.originalPlayer = playerDetour->Original<PlayerUpdateFn>();
		state.toGroundSpace = reinterpret_cast<ToGroundSpaceFn>(found->toGroundSpace);
		state.layout = *layout;
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		if (auto enabled = playerDetour->Enable(); !enabled)
			return enabled;
		state.playerDetour.emplace(std::move(*playerDetour));
		return {};
	}
}
