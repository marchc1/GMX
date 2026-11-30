#pragma once

#include "gmx/math/vector.h"
#include "gmx/world/island_mesh.h"
#include "gmx/world/ray_scene.h"
#include "gmx/world/sky_light.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <optional>
#include <vector>

namespace gmxbsp
{
	struct Map;
}

// An island's faces lit at run time the way vrad lights them: the world's sun (soft, over its spread angle) and sky,
// the island's own lights, and light bounced off its faces. Into pages laid out as its mesh's. In the island's own
// coordinates. Light is blocked by what blocks it in vrad, the world's opaque brushes and its displacements, but not by
// the island's sky shell or its 3D skybox. Static props don't block it, and other islands and the world's ground don't
// shade it

namespace gmx::world
{
	/// Rays a luxel: vrad's are 30 to the sun, 162 to the sky
	struct RelightQuality
	{
		int sunRays = 1;
		int skyRays = 16;
		int bounceRays = 0;
	};

	inline constexpr RelightQuality CoarseRelight{1, 16, 0};
	inline constexpr RelightQuality FineRelight{30, 162, 64};

	class IslandRelighter
	{
	public:
		/// hdr picks the map's HDR lights where it has them
		IslandRelighter(const gmxbsp::Map& map, const IslandMesh& mesh, bool hdr);

		std::size_t Luxels() const { return luxels_.size(); }

		/// The mesh's pages lit again, or nullopt when stopped
		std::optional<std::vector<LightmapPage>> Light(const SkyLight& sky, const RelightQuality& quality, int threads,
			const std::atomic<bool>& stop) const;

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
		};

		struct Occluders
		{
			std::vector<math::Vector3f> corners;
			std::vector<math::Vector3f> reflectivity;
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

		/// Light arriving at a point, in vrad's units: flat, then the bump bases
		std::array<math::Vector3f, 4> Direct(const math::Vector3f& position, const math::Vector3f& normal,
			const std::array<math::Vector3f, 3>* bump, const SkyLight& sky, const Sampling& sampling) const;

		std::vector<Luxel> luxels_;
		std::vector<Source> lights_;
		RayScene scene_;
		/// The scene's triangles: their normals, middles and textures' reflectivity
		std::vector<math::Vector3f> triangleNormals_;
		std::vector<math::Vector3f> triangleCentres_;
		std::vector<math::Vector3f> reflectivity_;
		/// The mesh's pages without their texels
		std::vector<LightmapPage> pages_;
	};
}
