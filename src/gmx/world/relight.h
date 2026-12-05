#pragma once

#include "gmx/gpu/ray_tracer.h"
#include "gmx/math/vector.h"
#include "gmx/world/bsp_insert_mesh.h"
#include "gmx/world/model_lighting.h"
#include "gmx/world/ray_scene.h"
#include "gmx/world/sky_light.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <initializer_list>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gmxbsp
{
	struct Map;
}

// A BSP-insert's faces lit at run time the way vrad lights them: the world's sun (soft, over its spread angle) and sky,
// the BSP-insert's own lights, switchable ones on, and light bounced off its faces. Into pages laid out as its mesh's. In the
// BSP-insert's own coordinates. Light is blocked by what blocks it in vrad, the world's opaque brushes and its displacements,
// but not by its 3D skybox, and a ray that reaches the BSP-insert's sky shell reaches the sky. Static props don't block it,
// and other BSP-inserts and the world's ground don't shade it.
// Its triangle mesh is lit at each luxel of its charts, at the nearest point of the chart's triangles, and blocks and
// bounces light from its front. Surroundings given in its coordinates, as a generated chunk's neighbours, block and
// bounce light the same way without being lit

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
		/// The sun's own light in the pages. Without it, RelitBspInsert::sun has it, traced with one ray a luxel, but for
		/// the luxels BspInsertRelighter::KeepSun keeps it in
		bool sun = true;
	};

	inline constexpr RelightQuality CoarseRelight{1, 16, 0, false};
	inline constexpr RelightQuality FineRelight{30, 162, 32, true};

	struct RelitBspInsert
	{
		std::vector<LightmapPage> pages;
		/// The sun's own light alone, laid out as pages, when the quality leaves it out of them
		std::vector<LightmapPage> sun;
		/// Ambient cubes for models at the positions asked for, as vrad bakes leaf ambient: the sky, light bounced off
		/// the BSP-insert, and its glowing surfaces. Not the sun or its other lights, which the engine adds per model
		std::vector<LightCube> probes;
	};

	/// What blocks and bounces the light BSP-inserts are relit by: solid triangles, a sky shell a ray reaching reaches the
	/// sky, and props, which only block it. Shared by those lit in the same place. Any thread
	class RelightScene
	{
	public:
		/// solid and props in the coordinates they're lit in, reflecting as map's texdata has their materials. No sky shell
		static std::shared_ptr<RelightScene> Of(const gmxbsp::Map& map, const TriangleMesh& solid, const TriangleMesh* props = nullptr);

		std::size_t Triangles() const { return normals.size(); }

	private:
		friend class BspInsertRelighter;

		struct Occluders
		{
			std::vector<math::Vector3f> corners;
			std::vector<math::Vector3f> reflectivity;
			/// The sky shell's sky sides, three corners a triangle
			std::vector<math::Vector3f> sky;
			/// The first of the props' triangles, all after it
			std::size_t propsFrom = SIZE_MAX;
		};

		/// clusterAt gives the PVS cluster a solid triangle bounces from, -1 for all without one
		RelightScene(Occluders occluders, const std::function<int(const math::Vector3f&)>& clusterAt);

		static Occluders WithProps(Occluders occluders, const gmxbsp::Map& map, const TriangleMesh* props);
		static Occluders OccludersOf(const gmxbsp::Map& map, std::initializer_list<const TriangleMesh*> meshes);
		/// Triangles halved until no side is over 1024: a few huge ones (the ground, big nodraw brushes) slow every ray
		static Occluders Split(Occluders occluders);

		/// Made the first time the CPU traces
		const RayScene& Embree() const;
		const RayScene& EmbreeSky() const;
		/// Made the first time it's asked for. Null without a GPU
		const gpu::RayTracer* Gpu() const;
		/// What each triangle bounces under sky, by make the first time it's asked for under that sky. Null when make gives none
		std::shared_ptr<const std::vector<math::Vector3f>> Bounced(const SkyLight& sky,
			const std::function<std::optional<std::vector<math::Vector3f>>()>& make) const;

		/// The solid triangles, then the sky shell's, then the props', as the GPU has them
		std::vector<math::Vector3f> corners;
		std::uint32_t solid = 0;
		std::uint32_t propsAt = 0;
		/// The solid triangles, then the props': their normals, middles, textures' reflectivity and clusters
		std::vector<math::Vector3f> normals;
		std::vector<math::Vector3f> centres;
		std::vector<math::Vector3f> reflectivity;
		std::vector<int> clusters;
		/// Whether what it bounces takes in the lamps of the BSP-insert lit in it, there being only that one
		bool lamps = false;

		mutable std::optional<RayScene> embree_;
		mutable std::optional<RayScene> embreeSky_;
		mutable std::once_flag embreeOnce_;
		mutable std::unique_ptr<gpu::RayTracer> gpu_;
		mutable std::once_flag gpuOnce_;
		mutable std::mutex bouncedMutex_;
		mutable std::optional<SkyLight> bouncedSky_;
		mutable std::shared_ptr<const std::vector<math::Vector3f>> bounced_;
	};

	class BspInsertRelighter
	{
	public:
		/// hdr picks the map's HDR lights where it has them. triangles is what mesh's charts were made from. props shadow
		/// the lightmaps but not the models Reaches is asked about, as the engine's light cache only sees the world
		BspInsertRelighter(const gmxbsp::Map& map, const BspInsertMesh& mesh, bool hdr, const TriangleMesh* triangles = nullptr,
			const TriangleMesh* surroundings = nullptr, const TriangleMesh* props = nullptr);
		/// Lit in scene, shared with others lit in the same place, whose coordinates are the map's plus offset. around is
		/// what scene's solid triangles were made from, in its coordinates, the map's own from skip.first up to skip.second
		BspInsertRelighter(const gmxbsp::Map& map, const BspInsertMesh& mesh, bool hdr, const TriangleMesh* triangles,
			std::shared_ptr<const RelightScene> scene, const math::Vector3d& offset, const TriangleMesh* around = nullptr,
			std::pair<std::size_t, std::size_t> skip = {});

		~BspInsertRelighter();

		std::size_t Luxels() const { return luxelCount_; }

		/// Whether Light lights on the GPU (gpu/ray_tracer.h): its luxels and the light its triangles bounce, by Shade, and its
		/// probes by rays noted, traced there and answered. Only when asked to and there's one
		bool OnGpu() const { return gpu_ != nullptr; }
		/// share is the share of the GPU's time it may take
		void UseGpu(bool use, float share = 1.0f);

		/// Luxels of the materials keeps is true for have the sun in the pages even when the quality leaves it out: their
		/// shaders don't draw it. Names in lower case
		void KeepSun(const std::function<bool(std::string_view material)>& keeps);

		/// The mesh's pages lit again, and ambient cubes at probes, or nullopt when stopped. onWorker runs first on each of
		/// its threads
		std::optional<RelitBspInsert> Light(const SkyLight& sky, const RelightQuality& quality, int threads, const std::atomic<bool>& stop,
			std::span<const math::Vector3d> probes = {}, const std::function<void()>& onWorker = {}) const;

		/// LightReaches through the BSP-insert's scene, for lighting's lights and the sun going sunDirection
		bool Reaches(const ModelLighting& lighting, const math::Vector3f& sunDirection, int light, const math::Vector3d& point) const;
		/// Reaches for each light and point asked about, traced together on the GPU when Light is
		std::vector<std::uint8_t> Reaches(const ModelLighting& lighting, const math::Vector3f& sunDirection,
			std::span<const std::pair<int, math::Vector3d>> asks) const;

	private:
		/// Where a face is lit, vrad's sample: the middle of the face's part of the square from luxel x, y to x + 1, y + 1.
		/// A displacement's is at its luxel
		struct Luxel
		{
			math::Vector3f position;
			math::Vector3f normal;
			/// vrad's bump basis normals, bumped faces only
			std::array<math::Vector3f, 3> bump{};
			bool bumped = false;
			/// Where its point is in the PVS
			int cluster = -1;
			/// Its face in grids_, and its square on it
			std::uint32_t grid = 0;
			std::uint16_t x = 0;
			std::uint16_t y = 0;
			/// In materials_
			std::uint32_t material = 0;
			/// Its middle and its part's bounds, in its face's luxel space
			float s = 0.0f;
			float t = 0.0f;
			std::array<float, 2> mins{};
			std::array<float, 2> maxs{};
		};

		/// A face's lightmap and its samples by square, -1 where the face doesn't reach
		struct Grid
		{
			int width = 0;
			int height = 0;
			std::vector<std::int32_t> luxels;
			int page = 0;
			/// Of its first flat luxel on the page; the bump ones are width further each
			std::size_t texel = 0;
			std::size_t pageWidth = 0;
			bool bumped = false;
			/// A displacement's or a mesh chart's: its luxels are written as they're lit, not gathered
			bool displacement = false;
			/// A mesh chart's. Its buried luxels take their open neighbours' light
			bool mesh = false;
			/// A face's whose material KeepSun keeps the sun in
			bool sunKept = false;
			/// Luxel space: s = Dot(axes[0], p) + offsets[0], and the point at s, t is origin + s u + t v
			std::array<math::Vector3d, 2> axes{};
			std::array<double, 2> offsets{};
			math::Vector3d origin;
			math::Vector3d u;
			math::Vector3d v;
			/// Faces sharing a corner with it, within 45 degrees: their samples light its luxels by the edge too
			std::vector<std::uint32_t> neighbours;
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

		/// Its luxels, lights and pages. around's triangles count in its vertex normals, less aroundOrigin
		BspInsertRelighter(const gmxbsp::Map& map, const BspInsertMesh& mesh, bool hdr, const TriangleMesh* triangles,
			const TriangleMesh* around, const math::Vector3d& aroundOrigin, std::pair<std::size_t, std::size_t> skip);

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

		/// Where rays go when traced on the GPU: noted, then answered from the GPU's hits in the same order
		class Rays;

		/// Light arriving at a point, in vrad's units: flat, then the bump bases. Only from lights the point's cluster sees
		/// in the PVS, as in vrad
		std::array<math::Vector3f, 4> Direct(const math::Vector3f& position, const math::Vector3f& normal,
			const std::array<math::Vector3f, 3>* bump, const SkyLight& sky, const Sampling& sampling, int cluster,
			unsigned terms = AllTerms, Rays* rays = nullptr) const;

		/// The PVS cluster a point is in, -1 in solid
		int ClusterAt(const math::Vector3f& point) const;

		/// Whether something blocks a ray before it reaches the sky shell, or within maxDistance without one
		bool BlocksSky(const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance, bool props = true) const;

		/// Whether a luxel's point is inside a brush, as where a face runs under another: most short rays from it hit
		/// the inside of a triangle
		bool Buried(const Luxel& luxel, Rays* rays = nullptr) const;

		/// What reaches a point facing normal off the scene's triangles, by cosine-weighted rays
		math::Vector3f Bounce(const math::Vector3f& position, const math::Vector3f& normal, const std::vector<math::Vector3f>& bounced,
			int count, float spin, Rays* rays = nullptr) const;
		/// BlocksSky, on the GPU with rays
		bool SkyBlocked(Rays* rays, const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance, bool props = true) const;
		/// Whether anything but the sky shell is hit
		bool Blocked(Rays* rays, const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance) const;
		/// The scene's triangle a ray hits first, nullopt for none or the sky shell
		std::optional<std::uint32_t> FirstHit(Rays* rays, const math::Vector3f& origin, const math::Vector3f& direction, float maxDistance) const;

		std::vector<Luxel> luxels_;
		std::size_t luxelCount_ = 0;
		/// Its luxels' materials, lower case
		std::vector<std::string> materials_;
		/// The luxels KeepSun keeps the sun in. Empty for none
		std::vector<std::uint8_t> sunKept_;
		/// Which luxels are Buried, found the first time the map is lit
		mutable std::vector<std::uint8_t> buried_;
		mutable std::once_flag buriedOnce_;
		std::vector<Grid> grids_;
		std::vector<Source> lights_;
		const RayScene& Scene() const { return scene_->Embree(); }
		const RayScene& SkyScene() const { return scene_->EmbreeSky(); }
		std::shared_ptr<const RelightScene> scene_;
		/// The map's coordinates plus it are the scene's
		math::Vector3f offset_{};
		/// The scene's. Null when Light traces on the CPU
		const gpu::RayTracer* gpu_ = nullptr;
		float gpuShare_ = 1.0f;
		/// The map's tree and PVS
		ModelLighting visibility_;
		/// The mesh's pages without their texels
		std::vector<LightmapPage> pages_;
	};
}
