#pragma once

#include "gmx/math/vector.h"

#include <memory>
#include <span>

namespace gmxbsp
{
	struct Map;
}

namespace gmx::world
{
	class ModelLighting;
	struct Prop;
}

// BSP-inserts' static props, drawn instanced with GMX's own shaders on the game's device (render_thread.h): in each insert
// placement, a draw for each mesh of each model at each level of detail, with its props in view at that LOD. A prop's LOD
// is the engine's, from its origin's size on screen and the model's switch points. Those in a 3D skybox aren't drawn.
// Lit by the insert's ambient light at each prop and the world's sun, as the engine lights a prop without local lights.
// Materials take $basetexture, $detail (its scale, blend factor and mod2x blend), $color2, $alphatest and $nocull. Fog and
// HDR tone mapping are the view's, as the engine's shaders take them. A prop with fade distances fades out by the engine's
// alpha, dithered rather than blended. Models, materials and textures are read once and kept until the world changes.
// Not drawn yet: bump maps, $selfillum, $lod's replacement materials, r_lod, the level's and view's screen size fades,
// zooming pushing fades further out

namespace gmx::client
{
	/// An insert map's props, and the light at each
	class StaticProps;

	/// The map's own and more, in its coordinates. Null when there are none. Main thread
	std::shared_ptr<const StaticProps> StaticPropsOf(const gmxbsp::Map& map, std::span<const world::Prop> more,
		const world::ModelLighting& lighting);

	std::size_t PropCount(const StaticProps& props);

	/// The same props in another light
	std::shared_ptr<const StaticProps> Relit(const StaticProps& props, const world::ModelLighting& lighting);

	struct PropPlacement
	{
		std::shared_ptr<const StaticProps> props;
		math::Vector3d origin;
		int quarterTurns = 0;
	};

	/// The placements' props, in the view being drawn. Main thread
	void DrawStaticProps(std::span<const PropPlacement> placements);

	/// Lets every model, material and texture go, as when the world changes. Main thread
	void ForgetStaticPropFiles();
}
