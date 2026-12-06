#pragma once

#include "gmx/math/vector.h"
#include "gmx/world/model_lighting.h"
#include "gmx/world/sky_light.h"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace gmxbsp
{
	struct Map;
}

namespace gmx::world
{
	struct Prop;
}

// BSP-inserts' static props, drawn instanced with GMX's own shaders on the game's device (render_thread.h): in each insert
// placement, a draw for each mesh of each model at each level of detail, with its props in view at that LOD. A prop's LOD
// is the engine's, from its origin's size on screen and the model's switch points. Those in a 3D skybox aren't drawn.
// Lit as the engine lights a prop (world::LightModel): the insert's ambient light at it, with up to 4 of the insert's
// lights and the world's sun that reach it lighting each vertex. Bumped ones are lit a pixel at a time by the cube and the
// sun, as a bumped VertexLitGeneric is; their other lights come from one direction per vertex, the sum of theirs.
// The sun's light on them is shadowed a pixel at a time from the sun's tiles (client/sun_shadows.h) once the world's
// shaders have bound them in the frame, and they're drawn into the tiles, alpha tested ones cut out.
// Materials take $basetexture, $detail (its scale, blend factor and mod2x blend), $color2, $alphatest, $nocull, $bumpmap,
// $halflambert, $selfillum, $selfillumtint and $selfillummask. Fog and HDR tone mapping are the view's, as the engine's
// shaders take them. A prop with fade distances fades out by the engine's alpha, dithered rather than blended. Models,
// materials and textures are read once and kept until the world changes.
// Not drawn yet: $phong, $envmap, $lod's replacement materials, r_lod, light styles, the level's and view's screen size
// fades, zooming pushing fades further out

namespace gmx::client
{
	/// An insert map's props, and the light at each
	class StaticProps;

	/// The world's sun as a light for models
	world::Sun SunOf(const world::SkyLight& sky);

	/// The map's own and more, in its coordinates, lit as world::LightModel lights them with nothing blocking the lights.
	/// Null when there are none. Main thread
	std::shared_ptr<const StaticProps> StaticPropsOf(const gmxbsp::Map& map, std::span<const world::Prop> more,
		const world::ModelLighting& lighting, const std::optional<world::Sun>& sun);

	std::size_t PropCount(const StaticProps& props);

	/// Where each prop's light is worked out, the middle of its bounds, in the order Relit takes them
	std::vector<math::Vector3d> LightingPoints(const StaticProps& props);

	/// Each prop's highest point, in the same order
	std::vector<double> PropTops(const StaticProps& props);

	/// The same props in another light, a state for each of LightingPoints
	std::shared_ptr<const StaticProps> Relit(const StaticProps& props, std::span<const world::ModelLightState> states);

	/// The same with other lights: the states' local lights are indices into lights
	std::shared_ptr<const StaticProps> Relit(const StaticProps& props, std::span<const world::ModelLightState> states,
		std::vector<world::ModelLight> lights);

	struct PropPlacement
	{
		std::shared_ptr<const StaticProps> props;
		math::Vector3d origin;
		int quarterTurns = 0;
	};

	/// The placements' props, in the view being drawn. mirrored for a view seen in a mirror, as water's reflection is, which
	/// turns their faces inside out. Main thread
	void DrawStaticProps(std::span<const PropPlacement> placements, bool mirrored = false);

	/// The placements' props into the depth being drawn as clip sees them, both sides, alpha tested ones cut out: the sun's
	/// shadow tiles. clip takes points in the view's frame to D3D clip space, row major. Main thread
	/// viewport is the depth's rectangle being drawn into: x, y, width and height
	void DrawStaticPropDepth(std::span<const PropPlacement> placements, const std::array<float, 16>& clip, const std::array<int, 4>& viewport);

	/// Lets every model, material and texture go, as when the world changes. Main thread
	void ForgetStaticPropFiles();
}
