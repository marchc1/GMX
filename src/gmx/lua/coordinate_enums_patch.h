#pragma once

#include "gmx/patching/patch.h"

#include <string>

// Lua scripts that bound positions to the world read MIN_COORD_FLOAT and MAX_COORD_FLOAT (and the _INTEGER pair), the
// names Source's worldsize.h gives the world's limits. GMod doesn't define them, so scripts fall back to stock's
// +-16,384. On GMX they're GMX's world, +-2^33, set with the game's own enums (CLuaEnums, before any script runs).
// The client sets them when it's on a GMX server

namespace gmx::lua
{
	class CoordinateEnumsPatch final : public Patch
	{
	public:
		/// client: on the client, only on a GMX server
		explicit CoordinateEnumsPatch(bool client) : client_(client) {}

		std::string_view Name() const override { return client_ ? "client lua world limits" : "lua world limits"; }
		std::string_view Module() const override { return client_ ? "client.dll" : "server.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;

	private:
		bool client_;
	};
}
