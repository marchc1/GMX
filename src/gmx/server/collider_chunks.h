#pragma once

// The world's chunks stay loaded around every physics object that can move, near a player or not, so there's ground and
// everything else under it wherever it is

namespace gmx::server
{
	/// Once a server frame, before the chunks update
	void UpdateColliderChunks();
}
