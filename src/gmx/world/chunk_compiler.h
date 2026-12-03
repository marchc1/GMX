#pragma once

#include "gmx/world/generator.h"
#include "gmx/world/sky_light.h"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

// A chunk's generated brushes as a stock BSP, so it loads as a BSP-insert like any map: collision, physics, drawing
// and lighting. In the chunk's own coordinates, from origin. vbsp's work cut down to what generated content needs:
// no CSG (brushes are kept as they come), one leaf holding every brush and face, one cluster that sees itself, faces
// from the brushes' drawn sides with lightmaps of open ground light under sky, and the leaf's ambient the same.
// Brushes get axial bevels, not vbsp's edge bevels. A water brush's top is water's surface as vbsp marks it, unlit, and
// drawn from below with the brush's underside too; it gives the leaf its water data.
// The chunk's mesh and props stay beside the BSP. Each of the mesh's materials gets a texinfo in the BSP, where the
// engine looks up its surface, and the BSP's bounds take the mesh and the props' origins in

namespace gmx::world
{
	struct CompiledChunk
	{
		std::vector<std::uint8_t> bsp;
		/// In the chunk's coordinates
		TriangleMesh mesh;
		/// In the chunk's coordinates
		std::vector<Prop> props;
		/// Of the brushes, the mesh and the props' origins, in the chunk's coordinates
		partition::Bounds bounds;
		/// FNV-1a 64 of bsp, the mesh's lump and the props, for naming it
		std::uint64_t hash = 0;
	};

	/// World units a luxel covers on generated faces
	inline constexpr double GeneratedLuxelSize = 128.0;

	/// content's brushes, mesh and props: its BSP-inserts are placed on their own. Without sky, faces and ambient are fully
	/// lit
	std::expected<CompiledChunk, std::string> CompileChunk(const ChunkContent& content, const math::Vector3d& origin,
		const SkyLight* sky);
}
