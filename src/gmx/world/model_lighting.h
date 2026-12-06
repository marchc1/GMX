#pragma once

#include "gmx/math/vector.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace gmxbsp
{
	struct Map;
}

// What the engine lights a model with from a map: the leaf it's in, that leaf's ambient samples, and the map's world
// lights, with the PVS between their clusters. Read from a BSP-insert's BSP, so a model on a BSP-insert is lit from the
// BSP-insert's map instead of the main one. In the BSP-insert's own coordinates

namespace gmx::world
{
	/// Light arriving from +x, -x, +y, -y, +z and -z, linear
	struct LightCube
	{
		std::array<math::Vector3f, 6> faces{};
	};

	/// The cube of a BSP-insert turned by quarterTurns, in world axes
	LightCube QuarterTurned(const LightCube& cube, int quarterTurns);

	/// A world light as the map has it, origin in the BSP-insert's coordinates
	struct ModelLight
	{
		math::Vector3d origin;
		math::Vector3f intensity;
		math::Vector3f normal;
		int cluster = -1;
		int type = 0;
		int style = 0;
		float stopdot = 0.0f;
		float stopdot2 = 0.0f;
		float exponent = 0.0f;
		float radius = 0.0f;
		float constantAttn = 0.0f;
		float linearAttn = 0.0f;
		float quadraticAttn = 0.0f;
		int flags = 0;
		int texinfo = 0;
	};

	/// A world light with Mod_LoadWorldlights' fixups, as the engine keeps it: no attenuation is quadratic, a spot's
	/// exponent at least 1, and a radius under 1 worked out (ComputeLightRadius)
	ModelLight LoadedLight(ModelLight light, bool hdr);

	/// emittype_t
	enum LightType : int
	{
		EmitSurface = 0,
		EmitPoint = 1,
		EmitSpotlight = 2,
		EmitSkylight = 3,
		EmitQuakeLight = 4,
		EmitSkyAmbient = 5,
	};

	/// DWL_FLAGS_INAMBIENTCUBE: vrad put the light in the leaf ambient samples already
	constexpr int LightInAmbientCube = 0x1;

	/// A stock map's ambient lighting lump in the old layout, a CompressedLightCube per leaf: HDR where hdr and the map
	/// has it. Empty when the map has the current layout, or none. gmxbsplib doesn't read it
	std::vector<std::uint8_t> OldAmbientLighting(const std::filesystem::path& bsp, bool hdr);

	class ModelLighting
	{
	public:
		/// hdr picks the HDR ambient samples and lights where the map has them, as the engine does. An old map's ambient
		/// lighting, a cube per leaf (OldAmbientLighting), is one sample in the middle of each leaf
		static ModelLighting FromMap(const gmxbsp::Map& map, bool hdr, std::span<const std::uint8_t> oldAmbient = {});

		/// One leaf everywhere with one ambient sample, and the lights: a model in the open
		static ModelLighting OpenSky(const LightCube& cube, std::vector<ModelLight> lights = {});

		/// The leaf a point is in, down the world model's tree
		int LeafAt(const math::Vector3d& point) const;
		int ClusterOf(int leaf) const;

		/// The leaf's ambient samples blended for a point, as Mod_LeafAmbientColorAtPos does (engine.dll 0x18011dd60 in
		/// 2026.09.17): each weighted 1 / (distance² + 1). A leaf without samples borrows the leaf vrad named for it,
		/// or the nearest sample in the map. False when the map has none at all
		bool AmbientAt(int leaf, const math::Vector3d& point, LightCube& cube) const;

		/// Whether the PVS lets a cluster see another. Without vis, or from solid (-1), everything does
		bool ClusterSees(int from, int to) const;

		const std::vector<ModelLight>& Lights() const { return lights_; }

		/// Where its ambient samples are, in order
		std::vector<math::Vector3d> SamplePositions() const;

		/// The same with its ambient samples' cubes replaced, one per SamplePositions
		ModelLighting WithSamples(std::span<const LightCube> cubes) const;

	private:
		struct Node
		{
			int plane = 0;
			int children[2] = {};
		};
		struct Plane
		{
			math::Vector3d normal;
			double dist = 0.0;
		};
		struct Sample
		{
			LightCube cube;
			math::Vector3d position;
		};
		struct Leaf
		{
			int cluster = -1;
			std::uint32_t firstSample = 0;
			std::uint32_t samples = 0;
			/// The leaf vrad says to borrow from, for one without samples. -1 for none
			int borrow = -1;
		};

		bool Blend(const Leaf& leaf, const math::Vector3d& point, LightCube& cube) const;
		void ReadLightsAndVis(const gmxbsp::Map& map, bool hdr);

		int headNode_ = 0;
		std::vector<Node> nodes_;
		std::vector<Plane> planes_;
		std::vector<Leaf> leafs_;
		std::vector<Sample> samples_;
		std::vector<ModelLight> lights_;
		int clusters_ = 0;
		/// clusters_ rows of clusters_ bits
		std::vector<std::uint8_t> pvs_;
	};

	/// The world's sun as the engine's emit_skylight: the way it travels, and its colour as a light's
	struct Sun
	{
		math::Vector3f direction;
		math::Vector3f intensity;
	};

	/// r_worldlights, and the most the hardware takes: the lights that light a model one by one
	inline constexpr int MaxLocalLights = 4;
	/// The sun among a model's local lights
	inline constexpr int SunLight = -1;

	/// A LightingState_t: the ambient cube with the lights that didn't make it folded in, and the brightest few
	struct ModelLightState
	{
		LightCube cube;
		/// Indices into Lights(), or SunLight
		std::array<int, MaxLocalLights> locals{};
		int count = 0;
	};

	/// Whether a light gets to a point: a trace to a light's origin, blocked short of it by more than 8 units, or to the
	/// sky. light is an index into Lights() or SunLight
	using LightReaches = std::function<bool(int light, const math::Vector3d& point)>;

	/// What the engine lights a model at point with, the middle of its bounds (ComputeStaticLightingForCacheEntry and
	/// AddStaticLighting, as the model lighting patch runs them on a BSP-insert): the leaf's ambient, then each light
	/// without a light style the leaf's cluster sees, then the sun, through AddWorldLightToLightingState. The map's own
	/// sun and sky lights aren't used
	ModelLightState LightModel(const ModelLighting& lighting, const math::Vector3d& point, const std::optional<Sun>& sun,
		const LightReaches& reaches);
}
