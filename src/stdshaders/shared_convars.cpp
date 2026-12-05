// Convars the stdshaders in gmx.dll use but whose files gmx.dll doesn't build. In game they're one convar with the
// game's own stdshader_dx9 copies

#include "convar.h"

ConVar r_flashlight_version2( "r_flashlight_version2", "0", FCVAR_CHEAT | FCVAR_DEVELOPMENTONLY );
