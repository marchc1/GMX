#pragma once

#include "gmx/math/vector.h"
#include "gmx/partition/spatial_grid.h"
#include "gmx/world/triangle_mesh.h"

#include <array>
#include <cstdint>
#include <expected>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace gmxbsp
{
	struct Map;
}

// What GMX draws of a BSP-insert: its world faces, displacements and mesh as triangle batches, one material and one
// lightmap page each, with the vis clusters they're in, and the lightmap pages packed from the map's baked lighting. In
// the BSP-insert's own coordinates. The 3D skybox's faces aren't in it.
// A mesh's lightmaps are charts: its triangles facing most along the same axis, joined at their corners, seen down that
// axis. A chart has a luxel of border all round. The map has no light for them: they start at its leaf ambient's light
// from above

namespace gmx::world
{
	struct BspInsertVertex
	{
		math::Vector3f position;
		math::Vector3f normal;
		/// The basis the engine gives world surfaces (TangentSpaceComputeBasis): s across the normal and t, then t
		math::Vector3f tangentS;
		math::Vector3f tangentT;
		/// In texels: divided by the material's mapping size when drawn
		float base[2] = {};
		/// On the page
		float lightmap[2] = {};
		/// Page s from one bumped lightmap to the next
		float bumpOffset = 0.0f;
		/// 0xAARRGGBB
		std::uint32_t color = 0xffffffff;
		/// The engine's vertex specular, 0xAARRGGBB: a four-way blend material's weights
		std::uint32_t specular = 0xff;
	};

	struct BspInsertBatch
	{
		std::string material;
		/// The texture's average colour, linear, as vrad bounces light off it
		math::Vector3f reflectivity{1.0f, 1.0f, 1.0f};
		/// -1 for faces without a lightmap, drawn fully lit
		int page = -1;
		bool bumped = false;
		/// Water's surface, drawn with the water and not into its reflection or refraction
		bool water = false;
		std::vector<BspInsertVertex> vertices;
		std::vector<std::uint16_t> indices;
		/// Sorted. The batch is visible when any is
		std::vector<std::int32_t> clusters;
		partition::Bounds bounds;
	};

	/// A bumped face's lightmaps on a page: the flat one at x, y, then its three bump basis lightmaps to its right
	struct BumpedLightmap
	{
		int x = 0;
		int y = 0;
		int width = 0;
		int height = 0;
	};

	/// Linear light, the lightmap's value of 1 being full brightness
	struct LightmapPage
	{
		int width = 0;
		int height = 0;
		std::vector<math::Vector3f> texels;
		std::vector<BumpedLightmap> bumped;
	};

	/// Where a face's lightmap is: its luxels from x, y on the page, and when bumped its three bump lightmaps to their right
	struct FaceLightmap
	{
		/// In the map's faces
		std::size_t face = 0;
		int page = 0;
		int x = 0;
		int y = 0;
		int width = 0;
		int height = 0;
		bool bumped = false;
	};

	/// Where some of a mesh's triangles have their lightmap: luxel s = Dot(axes[0], p) + offsets[0] from x, y on the page,
	/// and t the same
	struct MeshChart
	{
		int page = 0;
		int x = 0;
		int y = 0;
		int width = 0;
		int height = 0;
		std::array<math::Vector3d, 2> axes{};
		std::array<double, 2> offsets{};
		/// In the mesh
		std::vector<std::uint32_t> triangles;
	};

	struct BspInsertMesh
	{
		std::vector<LightmapPage> pages;
		std::vector<FaceLightmap> lightmaps;
		std::vector<MeshChart> charts;
		std::vector<BspInsertBatch> batches;
		std::size_t faces = 0;
	};

	/// What's taken off meshes' texture coordinates where they're drawn, by material: the same for every mesh drawn with
	/// it, so meshes meet without a seam whatever its layers repeat at. The first coordinates drawn set it
	/// Any thread
	class TextureOrigins
	{
	public:
		std::array<double, 2> Of(const std::string& material, const double (&first)[2]);
		void Clear()
		{
			std::scoped_lock lock(mutex_);
			origins_.clear();
		}

	private:
		std::mutex mutex_;
		std::map<std::string, std::array<double, 2>, std::less<>> origins_;
	};

	struct BspInsertMeshOptions
	{
		/// The HDR lighting lump where the map has one
		bool hdr = false;
		/// Lightmaps go on one page, the smallest power of two that holds them, up to this on a side; past it on several
		int maxPageSize = 4096;
		/// A batch per vis cluster too, for drawing with vis; without, a batch per material and page
		bool splitClusters = true;
		/// Drawn with the map, in its coordinates
		const TriangleMesh* mesh = nullptr;
		/// Without, a mesh's texture coordinates are drawn as they are
		TextureOrigins* textureOrigins = nullptr;
		/// World units between a mesh's luxels
		double meshLuxelSize = 64.0;
		/// Walls this deep hung down from the mesh's border edges (BorderEdges, on this grid) and drawn, lit as the edge is:
		/// they hide cracks against coarser terrain beside it. Nothing collides with them, and the relighter doesn't see them
		double meshSkirt = 0.0;
		double meshSkirtGrid = 0.0;
	};

	std::expected<BspInsertMesh, std::string> BuildBspInsertMesh(const gmxbsp::Map& map, const BspInsertMeshOptions& options = {});

	/// The leaf a point is in, down the world model's tree
	int LeafAt(const gmxbsp::Map& map, const math::Vector3d& point);

	/// The 3D skybox's area, where its sky_camera is. -1 without one
	int SkyboxArea(const gmxbsp::Map& map);

	/// The BSP-insert from far away: drawn batches merged into as few as fit 16-bit indices, all in material, each vertex
	/// coloured with its texture's average colour in its light (gamma 2.2). No pages
	/// Lightmapped_4WayBlend's vertex specular: green, blue and alpha lay its second, third and fourth textures over
	/// what's under them. blend is the share of each
	std::uint32_t BlendSpecular(const std::array<std::uint8_t, 4>& blend);

	BspInsertMesh FarMeshOf(const BspInsertMesh& mesh, const std::vector<bool>& drawn, const std::string& material);

	/// A body of water in a BSP-insert, one of its leaf water data: where its surface and floor are, its surface's
	/// material, and the bounds of the leaves it fills
	struct BspInsertWater
	{
		double surfaceZ = 0.0;
		double minZ = 0.0;
		std::string material;
		partition::Bounds bounds;
	};

	/// Those of the map's water with leaves, by leaf water data
	std::vector<BspInsertWater> WaterOf(const gmxbsp::Map& map);
}
