// GMX lighting on the GPU, through Vulkan. vulkan-1.dll is loaded at run time, so vrad runs where there's none and
// lights on the CPU instead. The scene's triangles go into a BVH built here and traced in a compute shader.
// Positions are floats from the scene's origin, near the middle of the world.
// Work goes out in dispatches of a few hundred thousand points, each waited for. The driver resets the GPU when one
// runs too long
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace gmxgpu
{
	inline constexpr std::uint32_t None = 0xFFFFFFFFu;

	/// A triangle that blocks light. id: what a hit reports, for the lookup tables below or an instance's
	struct Triangle
	{
		float a[3], b[3], c[3];
		std::uint32_t id;
	};

	/// A surface whose light rays read where they land: a ground column's lightmap or a mesh's chart
	struct LookupSurface
	{
		/// In the light buffer, width * height luxels
		std::uint32_t lightOffset;
		std::uint32_t width, height;
		/// 1 for a column, read by position; 0 for a mesh, read through its triangles' luxel coordinates
		std::uint32_t column;
		/// A column's first luxel, from the scene's origin, and the units between its luxels
		float corner[3];
		float luxelSize;
		float reflectivity[3];
		float reserved;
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

	/// A point light is gathered at, from the scene's origin, and the way its surface faces
	struct Sample
	{
		float position[3];
		float normal[3];
	};

	class Tracer
	{
	public:
		/// Null without a Vulkan GPU that runs compute shaders, with why
		static std::unique_ptr<Tracer> Create(std::string &why);
		virtual ~Tracer() = default;

		virtual std::string DeviceName() const = 0;

		/// The scene, and what a ray that lands on a triangle reads: the triangles by id, the surfaces they show and the
		/// meshes' vertices. Triangle ids at or past lookupTriangles.size() read nothing
		virtual void SetScene( const std::vector<Triangle> &triangles, const std::vector<LookupTriangle> &lookupTriangles,
			const std::vector<LookupSurface> &surfaces, const std::vector<LookupVertex> &vertices ) = 0;

		/// The light on the surfaces, 3 floats a luxel, a luxel that nothing covers with a negative red
		virtual void SetLight( const std::vector<float> &light ) = 0;

		/// The light bounced onto each sample from a nudge off its surface: the mean over cosine weighted directions
		/// about its normal (hemisphere, about +z) of the light where they land times that surface's reflectivity, or
		/// nothing where they land on the back of a surface, leave the scene or read nothing. 3 floats a sample
		virtual std::vector<float> Gather( const std::vector<Sample> &samples, const std::vector<float> &hemisphere, float nudge,
			float maxDistance ) = 0;
	};
}
