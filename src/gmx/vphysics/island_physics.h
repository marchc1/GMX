#pragma once

// Loaded islands' world physics in this process's physics environment, made the way PhysCreateWorld_Shared makes the
// map's (client.dll 0x1802af1d0 in 2026.09.17): the world solid, the other solids with their contents, and the fluids
// with their controllers, at each island's origin. Gone again when the island's chunks are.
// vphysics keeps one world material table, the map's: an island's surfaces look their materials up in it, not in their
// own, so they can sound and slide like the wrong material. Its displacements have no physics

namespace gmx::vphysics
{
	/// Main thread, after the chunks update
	void UpdateIslandPhysics();
}
