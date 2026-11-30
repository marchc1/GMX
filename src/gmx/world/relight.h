#pragma once

#include "gmx/math/vector.h"
#include "gmx/world/island_mesh.h"
#include "gmx/world/model_lighting.h"
#include "gmx/world/ray_scene.h"
#include "gmx/world/sky_light.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

namespace gmxbsp
{
	struct Map;
}

// An island's faces lit at run time the way vrad lights them: the world's sun (soft, over its spread angle) and sky,
// the island's own lights, switchable ones on, and light bounced off its faces. Into pages laid out as its mesh's. In the
// island's own coordinates. Light is blocked by what blocks it in vrad, the world's opaque brushes and its displacements,
// but not by its 3D skybox, and a ray that reaches the island's sky shell reaches the sky. Static props don't block it,
// and other islands and the world's ground don't shade it

namespace gmx::world
{
	/// Rays a luxel: vrad's are 30 to the sun, 162 to the sky
	struct RelightQuality
	{
		int sunRays = 1;
		int skyRays = 16;
		int bounceRays = 0;
		/// Sky and bounce worked out at every other luxel each way and blended between
		bool halfResolution = false;
	};

	inline constexpr RelightQuality CoarseRelight{1, 16, 0, false};
	inline constexpr RelightQuality FineRelight{30, 162, 32, true};

	struct RelitIsland
	{
		std::vector<LightmapPage> pages;
		/// Ambient cubes for models at the positions asked for, as vrad bakes leaf ambient: the sky, light bounced off
		/// the island, and its glowing surfaces. Not the sun or its other lights, which the engine adds per model
		std::vector<LightCube> probes;
	};

	class IslandRelighter
	{
	public:
		/// hdr picks the map's HDR lights where it has them
		IslandRelighter(const gmxbsp::Map& map, const IslandMesh& mesh, bool hdr);

		std::size_t Luxels() const { return luxels_.size(); }

		/// The mesh's pages lit again, and ambient cubes at probes, or nullopt when stopped. onWorker runs first on each of
		/// its threads
		std::optional<RelitIsland> Light(const SkyLight& sky, const RelightQuality& quality, int threads, const std::atomic<bool>& stop,
			std::span<const math::Vector3d> probes = {}, const std::function<void()>& onWorker = {}) const;

	private:
		struct Luxel
		{
			math::Vector3f position;
			math::Vector3f normal;
			/// vrad's bump basis normals, bumped faces only
			std::array<math::Vector3f, 3> bump{};
			bool bumped = false;
			int page = 0;
			/// Of the flat luxel on the page; the bump ones are stride further each
			std::size_t texel = 0;
			std::size_t stride = 0;
			/// Where its point is in the PVS
			int cluster = -1;
			/// Its face in grids_, and its place on it
			std::uint32_t grid = 0;
			std::uint16_t x = 0;
			std::uint16_t y = 0;
		};

		/// A face's luxels by x and y, -1 where its lightmap vectors give no point
		struct Grid
		{
			int width = 0;
			int height = 0;
			std::vector<std::int32_t> luxels;
		};

		struct Source
		{
			math::Vector3f origin;
			math::Vector3f intensity;
			math::Vector3f normal;
			int type = 0;
			float stopdot = 0.0f;
			float stopdot2 = 0.0f;
			float exponent = 0.0f;
			float constantAttn = 0.0f;
			float linearAttn = 0.0f;
			float quadraticAttn = 0.0f;
			int cluster = -1;
		};

		struct Occluders
		{
			std::vector<math::Vector3f> corners;
			std::vector<math::Vector3f> reflectivity;
			/// The sky shell's sky sides, three corners a triangle
			std::vector<math::Vector3f> sky;
		};

		IslandRelighter(const gmxbsp::Map& map, const IslandMesh& mesh, bool hdr, Occluders&& occluders);

		static Occluders OccludersOf(const gmxbsp::Map& map);
		/// Triangles halved until no side is over 1024: a few huge ones (the ground, big nodraw brushes) slow every ray
		static Occluders Split(Occluders occluders);

		struct Sampling
		{
			int sunRays = 1;
			std::vector<math::Vector3f> sky;
		};

		enum Terms : unsigned
		{
			SunTerm = 1,
			SkyTerm = 2,
			/// Point and spot lights
			LampTerm = 4,
			/// Glowing surfaces
			SurfaceTerm = 8,
			AllTerms = 15,
		};

		/// Light arriving at a point, in vrad's units: flat, then the bump bases. Only from lights the point's cluster sees
		/// in the PVS, as in vrad
		std::array<math::Vector3f, 4> Direct(const math::Vector3f& position, const math::Vector3f& normal,
			const std::array<math::Vector3f, 3>* bump, const SkyLight& sky, const Sampling& sampling, int cluster,
			unsigned terms = AllTerms) const;

		/// The PVS cluster a point is in, -1 in solid
		int ClusterAt(const math::Vector3f& point) const;

		/// Whether something blocks a ray before it reaches the sky shell, or within maxDistance without one
		bool BlocksSky(const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance) const;

		/// Whether a luxel's point is inside a brush, as where a face runs under another: most short rays from it hit
		/// the inside of a triangle
		bool Buried(const Luxel& luxel) const;

		/// What reaches a point facing normal off the scene's triangles, by cosine-weighted rays
		math::Vector3f Bounce(const math::Vector3f& position, const math::Vector3f& normal, const std::vector<math::Vector3f>& bounced,
			int rays, float spin) const;

		std::vector<Luxel> luxels_;
		/// Which luxels are Buried, found the first time the map is lit
		mutable std::vector<std::uint8_t> buried_;
		mutable std::once_flag buriedOnce_;
		std::vector<Grid> grids_;
		std::vector<Source> lights_;
		RayScene scene_;
		RayScene skyScene_;
		/// The scene's triangles: their normals, middles and textures' reflectivity
		std::vector<math::Vector3f> triangleNormals_;
		std::vector<math::Vector3f> triangleCentres_;
		std::vector<math::Vector3f> reflectivity_;
		std::vector<int> triangleClusters_;
		/// The map's tree and PVS
		ModelLighting visibility_;
		/// The mesh's pages without their texels
		std::vector<LightmapPage> pages_;
	};
}
