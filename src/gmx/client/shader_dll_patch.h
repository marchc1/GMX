#pragma once

#include "gmx/patching/patch.h"

// gmx.dll is a shader DLL too. materialsystem loads it after the stock shader DLLs, as a base DLL rather than a mod
// one: shader lookup takes the last loaded DLL with the name (CShaderSystem::FindShader, materialsystem 0x180048da0 in
// 2026.09.17), and mod DLLs aren't allowed to replace base shaders

namespace gmx::client
{
	/// Leaves the game's own shaders in place: gmx.dll isn't loaded as a shader DLL
	inline constexpr std::string_view StockShadersOption = "-gmx_stock_shaders";

	class ShaderDllPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "client shader DLL"; }
		std::string_view Module() const override { return "materialsystem.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
