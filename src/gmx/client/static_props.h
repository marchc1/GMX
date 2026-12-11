#pragma once

#include "gmx/math/vector.h"
#include "gmx/world/model_lighting.h"

#include <array>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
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
// $halflambert, $selfillum, $selfillumtint, $selfillummask and $phong (its exponent or exponent texture, boost, fresnel
// ranges, tint, albedo tint and $basemapalphaphongmask). Fog and HDR tone mapping are the view's, as the engine's
// shaders take them. A prop with fade distances fades out by the engine's alpha, dithered rather than blended. Models,
// materials and textures are read once and kept until the world changes.
// The placements are kept in a quadtree of tiles (PropField). Where a node is far enough off that a model's largest props
// there are under 120 pixels across, all of them are drawn as that model's impostor, a quad each in one draw:
// a picture of LOD 0 from the nearest of 32 views around and above it, lit by its baked light shaped by its ambient cube.
// The water's reflection and refraction leave such props out, from three times that size.
// Not drawn: $envmap, $lod's replacement materials, r_lod, light styles, the level's and view's screen size
// fades, zooming pushing fades further out

namespace gmx::client
{
	/// Props, and the light at each
	class StaticProps;

	/// The ambient light at a point, in the props' coordinates
	using AmbientFn = std::function<world::LightCube(const math::Vector3d& point)>;

	/// Loads a model for StaticPropsOf ahead of it. Main thread
	void LoadPropModel(std::string_view name);

	/// Props placed in a tile, in its coordinates, each lit by its baked vertex light or the ambient light at the middle of
	/// its bounds. Null when there are none. Main thread, or any thread when LoadPropModel has had each of their models
	std::shared_ptr<const StaticProps> StaticPropsOf(std::span<const world::Prop> placed, const AmbientFn& ambientAt);

	std::size_t PropCount(const StaticProps& props);

	struct PropPlacement
	{
		std::shared_ptr<const StaticProps> props;
		math::Vector3d origin;
		int quarterTurns = 0;
	};

	/// The side of the water a view draws, as the engine's DRAWWORLDLISTS_DRAW_STRICTLYABOVEWATER and _STRICTLYUNDERWATER
	/// pick it: props wholly on the other side of its surface are left out
	struct WaterSide
	{
		/// In the frame
		double height = 0.0;
		bool above = true;
	};

	/// A map's placements in a quadtree of its tiles, each kind of prop in a node also in one run for its impostors
	class PropField;

	/// Null when there are none. Main thread
	std::shared_ptr<const PropField> PropFieldOf(std::span<const PropPlacement> placements, double tileSize);

	/// The field's props in the view being drawn. mirrored for a view seen in a mirror, as water's reflection is, which
	/// turns their faces inside out. waterView for the water's reflection or refraction. clip: a plane in clip space they're
	/// cut by, what's on its negative side left out, reach: how deep in the view props are drawn, and from: how deep
	/// something has to reach to be drawn. depthOnly writes no colour. Main thread
	void DrawPropField(const std::shared_ptr<const PropField>& field, bool mirrored = false, bool waterView = false,
		std::optional<WaterSide> side = std::nullopt, std::optional<std::array<float, 4>> clip = std::nullopt,
		double reach = std::numeric_limits<double>::infinity(), double from = 0.0, bool depthOnly = false);

	/// Lets every model, material and texture go, as when the world changes. Main thread
	void ForgetStaticPropFiles();

	/// The pixel shader constants for the view's fog, as the props' shaders take them in c2 to c4: the fog's parameters,
	/// its colour, and the eye's height and the tone mapping scale. Main thread
	std::array<float, 12> ViewFogConstants();
}
