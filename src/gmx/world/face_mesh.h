#pragma once

#include "gmx/world/brush_faces.h"
#include "gmx/world/island_mesh.h"
#include "gmx/world/sky_light.h"

#include <span>

// Generated faces as a mesh the island renderer draws: a batch per material, positions relative to an origin, and a
// small lightmap page with a texel per face, each lit the way vrad lights a surface that sees all of the sun and sky.
// Texture coordinates are taken relative to an anchor so they stay small. Meshes made with the same anchor line up,
// whatever the material's texture and detail scales

namespace gmx::world
{
	/// Without a sky the faces are fully lit
	IslandMesh FaceMesh(std::span<const BrushFace> faces, const math::Vector3d& origin, const math::Vector3d& anchor,
		const SkyLight* sky);
}
