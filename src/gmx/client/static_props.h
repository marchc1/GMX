#pragma once

#include "gmx/math/vector.h"
#include "gmx/world/model_lighting.h"

#include <functional>
#include <memory>
#include <span>

namespace gmx::world
{
	struct Prop;
}

// A GMX map's instances, drawn instanced with GMX's own shaders on the game's device (render_thread.h): in each placement,
// a draw for each mesh of each model at each level of detail, with its props in view at that LOD. A prop's LOD
// is the engine's, from its origin's size on screen and the model's switch points.
// Lit as the engine lights a prop: an ambient cube, with up to 4 lights lighting each vertex. Bumped ones are lit a pixel
// at a time by the cube, as a bumped VertexLitGeneric is; their lights come from one direction per vertex, the sum of
// theirs. A prop with baked vertex light (vrad's) takes it in place of the cube and lights on its meshes that aren't
// bumped, as VertexLitGeneric's STATIC_LIGHT_VERTEX does, read in the vertex shader from a texture of the tile's props'.
// Materials take $basetexture, $detail (its scale, blend factor and mod2x blend), $color2, $alphatest, $nocull, $bumpmap,
// $halflambert, $selfillum, $selfillumtint and $selfillummask. Fog and HDR tone mapping are the view's, as the engine's
// shaders take them. A prop with fade distances fades out by the engine's alpha, dithered rather than blended. Models,
// materials and textures are read once and kept until the world changes.
// Not drawn yet: $phong, $envmap, $lod's replacement materials, r_lod, light styles, the level's and view's screen size
// fades, zooming pushing fades further out

namespace gmx::client
{
	/// Props, and the light at each
	class StaticProps;

	/// The ambient light at a point, in the props' coordinates
	using AmbientFn = std::function<world::LightCube(const math::Vector3d& point)>;

	/// Props placed in a tile, in its coordinates, each lit by its baked vertex light or the ambient light at the middle of
	/// its bounds. Null when there are none. Main thread
	std::shared_ptr<const StaticProps> StaticPropsOf(std::span<const world::Prop> placed, const AmbientFn& ambientAt);

	std::size_t PropCount(const StaticProps& props);

	struct PropPlacement
	{
		std::shared_ptr<const StaticProps> props;
		math::Vector3d origin;
		int quarterTurns = 0;
	};

	/// The placements' props, in the view being drawn. mirrored for a view seen in a mirror, as water's reflection is, which
	/// turns their faces inside out. Main thread
	void DrawStaticProps(std::span<const PropPlacement> placements, bool mirrored = false);

	/// Lets every model, material and texture go, as when the world changes. Main thread
	void ForgetStaticPropFiles();
}
