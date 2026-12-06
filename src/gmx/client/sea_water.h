#pragma once

#include <expected>
#include <string>

// A GMX map's seas as the view's water (engine/client_view_patch.h): when the map shows the view none, the sea the eye is
// in, else the nearest (client/level_renderer.h), is handed to the client with its material, so it draws its reflection
// and refraction and fogs the view under it. Its fog is the material's ($fogenable, $fogcolor, $fogstart, $fogend), its
// $bottommaterial's from under it, as R_SetFogVolumeState sets them

namespace gmx::client
{
	std::expected<void, std::string> InstallSeaWater();
}
