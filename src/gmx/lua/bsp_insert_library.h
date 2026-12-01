#pragma once

#include "gmx/lua/lua_api.h"
#include "gmx/math/vector.h"

#include <expected>
#include <functional>
#include <string>

// gmx.islands: BSP-inserts placed while the map runs (engine/chunk_streaming.h). Each realm keeps its own, so a server
// tells its clients what it placed. Positions are the world's.
//   gmx.islands.Maps() -> { name, ... }: the maps in the maps folders
//   gmx.islands.Bounds(map) -> mins, maxs, or nil and why: the map's, in its own coordinates
//   gmx.islands.Place(id, map, origin, turns) -> true, or nil and why. turns: quarter turns, 0 to 3
//   gmx.islands.Remove(id) -> whether there was one
//   gmx.islands.Clear()
//   gmx.islands.List() -> { { id =, map =, origin =, turns = }, ... }
// On a client, also gmx.islands.Preview(map, origin, turns) to draw one see-through, and gmx.islands.Preview() to stop

namespace gmx::lua
{
	struct BspInsertPreviewHooks
	{
		std::function<void(const std::string& map, const math::Vector3d& origin, int turns)> show;
		std::function<void()> hide;
	};

	/// preview: the client's, null on a server
	std::expected<void, std::string> InstallBspInsertLibrary(const Api& api, lua_State* L, const BspInsertPreviewHooks* preview = nullptr);
}
