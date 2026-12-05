#pragma once

#include "gmx/patching/patch.h"

// Shaders named gmx_* compile at run time from the sources built into gmx.dll (shaders/shader_compiler.h) instead of
// loading from a .vcs. gmx_lightmappedgeneric_ps30 comes from lightmappedgeneric_ps2x.fxc. shaderapidx9 keeps its own
// lookups, binding and freeing. Only the D3D shaders of a static combo come from GMX

namespace gmx::client
{
	class ShaderApiPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "client run time shaders"; }
		std::string_view Module() const override { return "shaderapidx9.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
