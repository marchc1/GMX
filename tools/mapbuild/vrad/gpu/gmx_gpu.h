// GMX lighting on the GPU, through Vulkan. vulkan-1.dll is loaded at run time, so vrad runs where there's none and
// lights on the CPU instead. The scene's triangles go into a BVH built here and traced in compute shaders.
// Positions come in as doubles. On the GPU they're a cell, CellSize on a side, and a float from its corner, and a
// ray meets a triangle in the cells' difference plus the floats' difference. Points near each other compare exactly
// anywhere in the world, as in vrad's frames (frames.h) on the CPU.
// Work goes out in submissions sized from each pass's measured rays a second to take about a tenth of a second, each
// waited for: Windows resets a GPU that spends 2 s on one. Buffers are only made where the driver's memory budget has
// room for them, as Windows moving memory under a dispatch stalls it too. Where they don't fit, the call throws and
// vrad lights on the CPU
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace gmxgpu
{
	inline constexpr std::uint32_t None = 0xFFFFFFFFu;
	inline constexpr double CellSize = 1024.0;

	/// A triangle that blocks light. id: what a hit reports, for the lookup tables below or an instance's
	struct Triangle
	{
		double a[3], b[3], c[3];
		std::uint32_t id;
	};

	/// A surface whose light rays read where they land: a ground column's lightmap or a mesh's chart
	struct LookupSurface
	{
		/// Its first luxel in the slots, width * height of them
		std::uint32_t slotOffset;
		std::uint32_t width, height;
		/// A column's, read by position, or a mesh's, read through its triangles' luxel coordinates
		bool column;
		/// A column's first luxel and the units between its luxels
		double corner[3];
		float luxelSize;
		float reflectivity[3];
	};

	struct LookupVertex
	{
		/// In its chart, luxel k's centre at k + 0.5
		float luxel[2];
		float normal[3];
	};

	/// By triangle id: the surface it shows (None for a surface without light, or an instance), and a mesh triangle's
	/// vertices in the lookup vertices (None for the ground)
	struct LookupTriangle
	{
		std::uint32_t surface;
		std::uint32_t vertex[3];
	};

	/// A point light is gathered at and the way its surface faces
	struct Sample
	{
		double position[3];
		float normal[3];
	};

	enum class LightType : std::uint32_t
	{
		Point,
		Spot,
		Surface,
		Sun,
		SkyAmbient,
	};

	/// A light as vrad's directlight_t has it
	struct Light
	{
		LightType type;
		/// A sun's or sky's rays, in the directions
		std::uint32_t directionFirst, directionCount;
		double origin[3];
		float capDistance;
		float normal[3];
		float exponent;
		float intensity[3];
		float constantAttenuation, linearAttenuation, quadraticAttenuation;
		float stopdot, stopdot2;
		float startFade, endFade;
	};

	/// A point lit directly, with its normals: the flat one, then the bump ones
	struct DirectSample
	{
		double position[3];
		/// 1, or 4 when bumped
		std::uint32_t maps;
		float normals[4][3];
	};

	class Tracer
	{
	public:
		/// Null without a Vulkan GPU that runs compute shaders, with why
		static std::unique_ptr<Tracer> Create( std::string &why );
		virtual ~Tracer() = default;

		virtual std::string DeviceName() const = 0;

		/// The scene, and what a ray that lands on a triangle reads: the triangles by id, the surfaces they show, the
		/// meshes' vertices, and by each surface's luxel its place in the light, or None where nothing covers it.
		/// Triangle ids at or past lookupTriangles.size() read nothing
		virtual void SetScene( const std::vector<Triangle> &triangles, const std::vector<LookupTriangle> &lookupTriangles,
			const std::vector<LookupSurface> &surfaces, const std::vector<LookupVertex> &vertices, const std::vector<std::uint32_t> &slots ) = 0;

		/// The points Gather gathers at: count of them, asked for a run at a time as they're sent up, as
		/// samplesAt(first, count, out)
		virtual void SetSamples( std::size_t count, std::function<void( std::size_t, std::size_t, Sample * )> samplesAt ) = 0;

		/// The light on the surfaces' covered luxels, 3 floats each, where the slots say: count of them, asked for a run at
		/// a time as lightAt(first, count, out)
		virtual void SetLight( std::size_t count, const std::function<void( std::size_t, std::size_t, float * )> &lightAt ) = 0;

		/// The light bounced onto each sample from a nudge off its surface: the mean over cosine weighted directions
		/// about its normal (hemisphere, about +z) of the light where they land times that surface's reflectivity, or
		/// nothing where they land on the back of a surface, leave the scene or read nothing. Handed to gathered with
		/// the sample, 3 floats, in no order
		virtual void Gather( const std::vector<float> &hemisphere, float nudge, float maxDistance,
			const std::function<void( std::size_t, const float * )> &gathered ) = 0;

		/// The lights Direct adds up. directions: a sun's or sky's rays, 4 floats each, the way they go and how far
		virtual void SetLights( const std::vector<Light> &lights, const std::vector<float> &directions ) = 0;

		/// The lights on each sample, as vrad's GatherSampleLightSSE has them: each light's intensity times its falloff
		/// and its dot with each normal, shadowed by the scene. 4 maps of 3 floats a sample, unused maps 0.
		/// epsilon: EQUAL_EPSILON, surfaceOffset: DIST_EPSILON
		virtual std::vector<float> Direct( const std::vector<DirectSample> &samples, bool softenCosine, float epsilon,
			float surfaceOffset ) = 0;

		/// Ambient light at points, as vrad's ComputeAmbientFromSphericalSamples takes it: what a ray in each direction
		/// (directions, 3 floats each) brings back as Gather's do, or the sky's light where it leaves the scene, weighed
		/// into a cube's faces. 6 faces of 3 floats a point: +x, -x, +y, -y, +z, -z. By point, inside: whether it's in
		/// something as vrad's InSolid has it, more than two of six rays along the axes landing on backs. Those get no cube
		virtual std::vector<float> Ambient( const std::vector<std::array<double, 3>> &points, const std::vector<float> &directions,
			const float sky[3], float maxDistance, std::vector<char> &inside ) = 0;
	};
}
