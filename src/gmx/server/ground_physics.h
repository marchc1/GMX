#pragma once

// The world's ground for physics: static vphysics tiles under every physics object and player near it, made and
// dropped as they move. Its collision belongs to the world entity, as the map's own does

namespace gmx::server
{
	/// Once a server frame
	void UpdateGroundPhysics();
}
