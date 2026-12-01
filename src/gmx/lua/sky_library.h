#pragma once

#include "gmx/lua/lua_api.h"
#include "gmx/world/sky_light.h"

#include <expected>
#include <functional>
#include <optional>
#include <string>

// gmx.sky, on a client: the sun and sky lighting the world, as a light_environment's keys. Setting them lights BSP-inserts
// and the ground again, and models, until the map changes. The skybox is sv_skyname's.
//   gmx.sky.Get() -> { pitch =, yaw =, sun = { r, g, b, brightness }, ambient = { r, g, b, brightness }, spread =,
//     custom = whether they're set rather than the map's }, or nil on a map without a sun
//   gmx.sky.Set(keys): any of Get's fields, the rest kept
//   gmx.sky.Reset(): back to the map's own

namespace gmx::lua
{
	struct SkyHooks
	{
		std::function<std::optional<world::SkyKeys>()> get;
		std::function<bool()> custom;
		std::function<void(std::optional<world::SkyKeys>)> set;
	};

	std::expected<void, std::string> InstallSkyLibrary(const Api& api, lua_State* L, const SkyHooks& hooks);
}
