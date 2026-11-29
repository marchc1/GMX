#pragma once

// Loaded islands' world physics in this process's physics environment, made the way PhysCreateWorld_Shared makes the
// map's (client.dll 0x1802af1d0 in 2026.09.17): the world solid, the other solids with their contents, and the fluids
// with their controllers, at each island's origin. Gone again when the island's chunks are.
// The solids are rebuilt from the island's brushes the way vbsp builds them, without the sky and 3D skybox brushes
// its collision opened, once per map. Their triangles keep the map's own materials: vphysics has one table from a
// triangle's material number to a surface, filled from the main map, so an island's surfaces take free numbers in it.
// The fluids are the map's.
// Its displacements are triangle soups in their materials' surfaces, made once per map, the 3D skybox's left out

namespace gmx::vphysics
{
	/// Main thread, after the chunks update
	void UpdateIslandPhysics();
}
