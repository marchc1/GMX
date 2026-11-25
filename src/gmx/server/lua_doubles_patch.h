#pragma once

#include "gmx/patching/patch.h"

// Puts GMX's double Vector and entity position functions into each server Lua state,
// after InitLuaClasses made the metatables and before any script runs

namespace gmx::server
{
	class LuaDoublesPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "server lua doubles"; }
		std::string_view Module() const override { return "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
