#pragma once

#include "gmx/patching/patch.h"

#include <string_view>

// Tracks every entity (gmx::server::Entities) and keeps its double origin in step with vphysics.
// With the launch option it also samples the code that writes m_vecAbsOrigin and logs it, as the work queue

namespace gmx::server
{
	inline constexpr std::string_view TraceWritesOption = "-gmx_trace_writes";

	class EntitiesPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server entities"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
