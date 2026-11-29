#include "gmx/engine/sky_light_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/signature.h"
#include "gmx/platform/rtti.h"
#include "gmx/world/world.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <format>
#include <intrin.h>
#include <optional>
#include <vector>

namespace gmx::engine
{
	namespace
	{
		// IEngineTrace::TraceRay(const Ray_t&, unsigned mask, ITraceFilter*, trace_t*)
		constexpr int TraceRaySlot = 4;
		// Both sun tests (0x1801e0f16 and 0x1801e1370 in 2026.09.17): g_pEngineTraceClient->TraceRay(ray, MASK_OPAQUE,
		// filter, &tr), then `if (!(tr.surface.flags & SURF_SKY)) return 0.0f`
		constexpr const char* SunTestPattern = "FF 50 20 F6 85 ?? ?? ?? ?? 04 75 05 0F 57 C0";
		constexpr std::size_t SunTestReturn = 3;
		constexpr std::size_t SunTests = 2;

		// trace_t
		constexpr std::ptrdiff_t TraceFraction = 0x2C;
		constexpr std::ptrdiff_t TraceAllSolid = 0x36;
		constexpr std::ptrdiff_t TraceStartSolid = 0x37;
		/// csurface_t::flags
		constexpr std::ptrdiff_t TraceSurfaceFlags = 0x4A;
		constexpr std::uint16_t SurfSky = 0x4;

		using TraceRayFn = void (*)(void* self, const void* ray, unsigned mask, void* filter, std::byte* trace);

		struct State
		{
			std::optional<Detour> detour;
			TraceRayFn original = nullptr;
			std::vector<std::uintptr_t> sunTests;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		template <class T>
		T Get(const std::byte* base, std::ptrdiff_t offset)
		{
			T value;
			std::memcpy(&value, base + offset, sizeof(T));
			return value;
		}

		void TraceRayHook(void* self, const void* ray, unsigned mask, void* filter, std::byte* trace)
		{
			auto& state = Current();
			auto from = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
			state.original(self, ray, mask, filter, trace);
			if (std::ranges::find(state.sunTests, from) == state.sunTests.end() || !world::CurrentWorld())
				return;
			if (Get<float>(trace, TraceFraction) < 1.0f || Get<bool>(trace, TraceStartSolid) || Get<bool>(trace, TraceAllSolid))
				return;
			auto flags = static_cast<std::uint16_t>(Get<std::uint16_t>(trace, TraceSurfaceFlags) | SurfSky);
			std::memcpy(trace + TraceSurfaceFlags, &flags, sizeof(flags));
		}
	}

	std::expected<void, std::string> SkyLightPatch::Apply(const ModuleImage& image)
	{
		auto& state = Current();
		auto signature = Signature::Parse(SunTestPattern);
		if (!signature)
			return std::unexpected(signature.error());
		auto found = signature->FindAll(image.code);
		if (found.size() != SunTests)
			return std::unexpected(std::format("{} sun tests found, expected {}", found.size(), SunTests));
		auto code = reinterpret_cast<std::uintptr_t>(image.code.data());
		for (auto at : found)
			state.sunTests.push_back(code + at + SunTestReturn);

		auto vtable = platform::FindVTable(image, "CEngineTraceClient");
		if (!vtable)
			return std::unexpected(vtable.error());
		auto detour = Detour::Create(reinterpret_cast<void*>((*vtable)[TraceRaySlot]), reinterpret_cast<void*>(&TraceRayHook));
		if (!detour)
			return std::unexpected(detour.error());
		state.original = detour->Original<TraceRayFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour = std::move(*detour);
		return {};
	}
}
