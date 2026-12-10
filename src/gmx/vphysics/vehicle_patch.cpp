#include "gmx/vphysics/vehicle_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/vphysics/ivp.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/vehicle_sites.h"
#include "gmx/vphysics/vphysics_binary.h"

#include <cmath>
#include <cstring>
#include <format>
#include <optional>

namespace gmx::vphysics
{
	namespace
	{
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
			// from sites::
			std::ptrdiff_t airboatBody = 0;
			std::ptrdiff_t firstObject = 0;
			std::ptrdiff_t secondObject = 0;
			std::ptrdiff_t secondCorePosition = 0;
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
			auto* pushed = At<std::byte*>(actuator, state.firstObject);
			auto* core = pushed ? At<std::byte*>(pushed, state.binary.coreOffset) : nullptr;
			auto* origin = core ? &At<double>(core, state.binary.coreOriginOffset) : nullptr;
			auto* anchor = &At<float>(actuator, state.secondCorePosition);
			if (!origin || !IsFarIvp(origin) || !IsVerticalAnchor(anchor) || !AtWorldOrigin(At<std::byte*>(actuator, state.secondObject)))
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
			auto* body = At<std::byte*>(controller, state.airboatBody);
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
		auto force = sites::ForceSimulate.Resolve(image);
		if (!force)
			return std::unexpected(force.error());
		auto airboat = sites::AirboatSimulate.Resolve(image);
		if (!airboat)
			return std::unexpected(airboat.error());
		return VehicleSites{.forceSimulate = force->Address(), .airboatSimulate = airboat->Address()};
	}

	std::expected<void, std::string> VehiclePatch::Apply(const ModuleImage& image)
	{
		auto found = VehicleSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());
		auto binary = VPhysicsBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto airboatBody = sites::AirboatBody.Get();
		auto firstObject = sites::ActuatorFirstObject.Get();
		auto secondObject = sites::ActuatorSecondObject.Get();
		auto secondCorePosition = sites::ActuatorSecondCorePosition.Get();
		for (const auto* offset : {&airboatBody, &firstObject, &secondObject, &secondCorePosition})
		{
			if (!*offset)
				return std::unexpected(offset->error());
		}
		auto detour = Detour::Create(reinterpret_cast<void*>(found->forceSimulate), reinterpret_cast<void*>(&SimulateHook));
		if (!detour)
			return std::unexpected(detour.error());
		auto airboat = Detour::Create(reinterpret_cast<void*>(found->airboatSimulate), reinterpret_cast<void*>(&AirboatSimulateHook));
		if (!airboat)
			return std::unexpected(airboat.error());
		auto& state = Current();
		state.binary = *binary;
		state.airboatBody = *airboatBody;
		state.firstObject = *firstObject;
		state.secondObject = *secondObject;
		state.secondCorePosition = *secondCorePosition;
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
