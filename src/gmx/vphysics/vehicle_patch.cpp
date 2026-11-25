#include "gmx/vphysics/vehicle_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/signature.h"
#include "gmx/vphysics/ivp.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/vphysics_binary.h"

#include <cmath>
#include <cstring>
#include <format>
#include <optional>

namespace gmx::vphysics
{
	namespace
	{
		// IVP_Actuator_Force::do_simulation_controller: returns early on a zero force, then works out both anchors'
		// world positions from their cores' PSI matrices
		constexpr const char* ForceSimulatePattern =
			"48 8B C4 48 89 58 18 4C 89 70 20 55 48 8D 68 A1 48 81 EC B0 00 00 00 0F 29 70 E8 0F 57 C0 "
			"F3 0F 10 B1 D0 00 00 00 4C 8B F2 0F 5A F6 48 8B D9 66 0F 2E F0 0F 84 ?? ?? ?? ?? 48 89 70 08 "
			"48 8D 51 50 48 89 78 10 4C 8D 45 07 48 8B 41 30 48 8B B8 E8 00 00 00 48 8B 81 80 00 00 00";

		// CPhysics_Airboat::do_simulation_controller: caches the body's core, then its rays from the PSI matrix
		constexpr const char* AirboatSimulatePattern =
			"48 8B C4 48 89 50 10 53 56 57 41 56 41 57 48 81 EC 80 04 00 00 48 8B D9 48 89 68 18 4C 89 60 D0 "
			"4C 8B F2 48 8B 41 50 48 8B 88 E8 00 00 00 48 89 4B 30 48 8D B9 90 00 00 00 48 81 C1 40 01 00 00";
		// its body
		constexpr std::ptrdiff_t AirboatBody = 0x50;

		// IVP_Actuator_Force: each anchor's object, and the anchor's position in its core (IVP_U_Float_Point)
		constexpr std::ptrdiff_t FirstObject = 0x30;
		constexpr std::ptrdiff_t SecondObject = 0x80;
		constexpr std::ptrdiff_t SecondCorePosition = 0xA0;

		// "Real far downwards so it appears vertical"
		constexpr float AnchorDistance = 1e8f;

		using SimulateFn = void (*)(std::byte* actuator, void* event);

		struct State
		{
			VPhysicsBinary binary;
			std::optional<Detour> detour;
			std::optional<Detour> airboatDetour;
			SimulateFn original = nullptr;
			SimulateFn originalAirboat = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		template <class T>
		T& At(std::byte* base, std::ptrdiff_t offset)
		{
			return *reinterpret_cast<T*>(base + offset);
		}

		/// The car system's far anchor: one axis at 1e8, the others 0
		bool IsVerticalAnchor(const float* position)
		{
			int far = 0;
			for (int i = 0; i < 3; ++i)
			{
				if (std::abs(position[i]) == AnchorDistance)
					++far;
				else if (position[i] != 0.0f)
					return false;
			}
			return far == 1;
		}

		/// The static object: its core is the world
		bool AtWorldOrigin(std::byte* object)
		{
			auto& state = Current();
			auto* core = object ? At<std::byte*>(object, state.binary.coreOffset) : nullptr;
			if (!core)
				return false;
			auto* origin = &At<double>(core, state.binary.coreOriginOffset);
			return origin[0] == 0.0 && origin[1] == 0.0 && origin[2] == 0.0;
		}

		void SimulateHook(std::byte* actuator, void* event)
		{
			auto& state = Current();
			auto* pushed = At<std::byte*>(actuator, FirstObject);
			auto* core = pushed ? At<std::byte*>(pushed, state.binary.coreOffset) : nullptr;
			auto* origin = core ? &At<double>(core, state.binary.coreOriginOffset) : nullptr;
			auto* anchor = &At<float>(actuator, SecondCorePosition);
			if (!origin || !IsFarIvp(origin) || !IsVerticalAnchor(anchor) || !AtWorldOrigin(At<std::byte*>(actuator, SecondObject)))
				return state.original(actuator, event);

			float saved[3];
			std::memcpy(saved, anchor, sizeof(saved));
			for (int i = 0; i < 3; ++i)
				anchor[i] = static_cast<float>(origin[i] + saved[i]);
			state.original(actuator, event);
			std::memcpy(anchor, saved, sizeof(saved));
		}

		/// The airboat traces its pontoons' rays through the game from float positions. Far out it runs next to the
		/// origin, its traces in a frame there
		void AirboatSimulateHook(std::byte* controller, void* event)
		{
			auto& state = Current();
			auto* body = At<std::byte*>(controller, AirboatBody);
			auto* core = body ? At<std::byte*>(body, state.binary.coreOffset) : nullptr;
			auto* origin = core ? &At<double>(core, state.binary.coreOriginOffset) : nullptr;
			if (!origin || !IsFarIvp(origin))
				return state.originalAirboat(controller, event);

			IvpPoint shift{origin[0], origin[1], origin[2]};
			engine::QueryFrame frame(ToHlPosition(shift));
			RelativeCore relative(origin, &At<double>(core, state.binary.corePositionOffset), shift);
			state.originalAirboat(controller, event);
		}
	}

	std::expected<VehicleSites, std::string> VehicleSites::Locate(const ModuleImage& image)
	{
		auto pattern = Signature::Parse(ForceSimulatePattern);
		if (!pattern)
			return std::unexpected(pattern.error());
		auto at = pattern->FindUnique(image.code);
		if (!at)
			return std::unexpected(std::format("IVP_Actuator_Force::do_simulation_controller: {}", at.error()));
		auto airboatPattern = Signature::Parse(AirboatSimulatePattern);
		if (!airboatPattern)
			return std::unexpected(airboatPattern.error());
		auto airboat = airboatPattern->FindUnique(image.code);
		if (!airboat)
			return std::unexpected(std::format("CPhysics_Airboat::do_simulation_controller: {}", airboat.error()));
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
		return VehicleSites{.forceSimulate = code + *at, .airboatSimulate = code + *airboat};
	}

	std::expected<void, std::string> VehiclePatch::Apply(const ModuleImage& image)
	{
		auto sites = VehicleSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());
		auto binary = VPhysicsBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto detour = Detour::Create(reinterpret_cast<void*>(sites->forceSimulate), reinterpret_cast<void*>(&SimulateHook));
		if (!detour)
			return std::unexpected(detour.error());
		auto airboat = Detour::Create(reinterpret_cast<void*>(sites->airboatSimulate), reinterpret_cast<void*>(&AirboatSimulateHook));
		if (!airboat)
			return std::unexpected(airboat.error());
		auto& state = Current();
		state.binary = *binary;
		state.original = detour->Original<SimulateFn>();
		state.originalAirboat = airboat->Original<SimulateFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		if (auto enabled = airboat->Enable(); !enabled)
			return enabled;
		state.airboatDetour.emplace(std::move(*airboat));
		return {};
	}
}
