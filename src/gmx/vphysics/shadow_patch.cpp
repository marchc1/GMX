#include "gmx/vphysics/shadow_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/ivp.h"
#include "gmx/vphysics/position_patch.h"

#include <format>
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

		using UpdateFn = void (*)(std::byte* controller, const float* position, const float* angles, float secondsToArrival);
		using WakeFn = void (*)(void* object);

		struct State
		{
			std::optional<Detour> detour;
			UpdateFn original = nullptr;
		};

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
			auto target = engine::RegisteredPoint(position);
			if (!target)
				target = EntityOriginBehind(object, {position[0], position[1], position[2]});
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
		return ShadowSites{.update = update};
	}

	std::expected<void, std::string> ShadowPatch::Apply(const ModuleImage& image)
	{
		auto sites = ShadowSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(sites->update), reinterpret_cast<void*>(&UpdateHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto& state = Current();
		state.original = detour->Original<UpdateFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		return {};
	}
}
