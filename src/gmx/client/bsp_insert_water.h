#pragma once

#include <expected>
#include <string>

// The BSP-inserts' water and a GMX map's seas as the view's (engine/client_view_patch.h): when the map shows the view
// none, the water the eye is in, else the nearest up close (client/bsp_insert_renderer.h, client/level_renderer.h), is
// handed to the client with its material, so it draws its reflection and refraction and fogs the view under it. Its fog
// is the material's ($fogenable, $fogcolor, $fogstart, $fogend), its $bottommaterial's from under it, as
// R_SetFogVolumeState sets them

namespace gmx::client
{
	std::expected<void, std::string> InstallBspInsertWater();
}
