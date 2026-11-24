#pragma once

#include "gmx/patching/patch.h"

#include <string_view>

// Shadows every entity's m_vecAbsOrigin with a double and logs the code that writes the float.
// Nothing reads the doubles yet, so this only finds the work for the server step.
// Always checks it can find its way around server.dll; only hooks with the launch option

namespace gmx::server
{
	inline constexpr std::string_view TraceWritesOption = "-gmx_trace_writes";

	class OriginMirrorPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server origin mirror"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
