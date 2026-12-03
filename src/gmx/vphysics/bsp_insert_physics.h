#pragma once

// Loaded BSP-inserts' world physics in this process's physics environment, made the way PhysCreateWorld_Shared makes the
// map's (client.dll 0x1802af1d0 in 2026.09.17): the world solid, the other solids with their contents, and the fluids
// with their controllers, at each BSP-insert's origin. Gone again when the BSP-insert's chunks are.
// The solids are rebuilt from the BSP-insert's brushes the way vbsp builds them, without the sky and 3D skybox brushes
// its collision opened, once per map. Their triangles keep the map's own materials: vphysics has one table from a
// triangle's material number to a surface, filled from the main map, so a BSP-insert's surfaces take free numbers in it.
// The fluids are the map's. A generated map's water brushes are one fluid, as vbsp would write it.
// Its displacements are triangle soups in their materials' surfaces, made once per map, the 3D skybox's left out

namespace gmx::vphysics
{
	/// Main thread, after the chunks update
	void UpdateBspInsertPhysics();
}
