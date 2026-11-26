#include "gmx/client/showpos_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/platform/rtti.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <optional>

namespace gmx::client
{
	namespace
	{
		// IMatSystemSurface::DrawColoredText(font, x, y, r, g, b, a, format, ...), which CFPSPanel::Paint draws with
		constexpr int DrawColoredTextSlot = 169;
		constexpr const char* PositionFormat = "pos:  %.02f %.02f %.02f";

		using DrawColoredTextFn = void (*)(void* surface, unsigned long font, int x, int y, int r, int g, int b, int a,
			const char* format, ...);

		struct State
		{
			std::optional<Detour> detour;
			DrawColoredTextFn original = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		void DrawColoredTextHook(void* surface, unsigned long font, int x, int y, int r, int g, int b, int a, const char* format, ...)
		{
			char line[1024];
			va_list arguments;
			va_start(arguments, format);
			auto frame = engine::ClientFrame();
			if (frame && std::strcmp(format, PositionFormat) == 0)
			{
				double px = va_arg(arguments, double);
				double py = va_arg(arguments, double);
				double pz = va_arg(arguments, double);
				std::snprintf(line, sizeof(line), PositionFormat, px + frame->x, py + frame->y, pz + frame->z);
			}
			else
				std::vsnprintf(line, sizeof(line), format, arguments);
			va_end(arguments);
			Current().original(surface, font, x, y, r, g, b, a, "%s", line);
		}
	}

	std::expected<void, std::string> ShowPosPatch::Apply(const ModuleImage& image)
	{
		auto vtable = platform::FindVTable(image, "CMatSystemSurface");
		if (!vtable)
			return std::unexpected(vtable.error());
		auto& state = Current();
		auto detour = Detour::Create(reinterpret_cast<void*>((*vtable)[DrawColoredTextSlot]), reinterpret_cast<void*>(&DrawColoredTextHook));
		if (!detour)
			return std::unexpected(detour.error());
		state.original = detour->Original<DrawColoredTextFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour = std::move(*detour);
		return {};
	}
}
