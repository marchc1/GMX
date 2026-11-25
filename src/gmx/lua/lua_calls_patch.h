#pragma once

#include "gmx/patching/patch.h"

// Lua always speaks world space. When C++ that works in a query frame (a far player's movement) calls into Lua,
// the frame is set aside for as long as Lua runs

namespace gmx::lua
{
	class LuaCallsPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "lua calls in world space"; }
		std::string_view Module() const override { return "lua_shared.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
