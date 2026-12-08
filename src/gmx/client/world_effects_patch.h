#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

// What the engine puts on the world's surfaces, and on a GMX map has no BSP surfaces for: decals shot at the world entity
// (IVEfx DecalShoot, DecalColorShoot, PlayerDecalShoot), the shadows and flashlights IShadowMgr projects, and the
// dynamic lights. Kept here, in world space, for the level renderer to draw over the map's own surfaces.
// The engine still gets every call

namespace gmx::client
{
	struct WorldDecal
	{
		/// A decal index's material, by name
		std::string name;
		/// A player's spray: its own material, and the data its proxy binds with
		void* material = nullptr;
		void* proxy = nullptr;
		math::Vector3d position;
		/// Which way its texture's s runs, if the caller says
		std::optional<math::Vector3d> sAxis;
		/// 0xAARRGGBB
		std::uint32_t color = 0xffffffff;
	};

	/// The decals shot at the world since the last call. Main thread
	std::vector<WorldDecal> TakeWorldDecals();
	/// How many times r_cleardecals has run
	std::uint64_t WorldDecalClears();

	/// A shadow or flashlight IShadowMgr has
	struct WorldShadow
	{
		void* material = nullptr;
		void* proxy = nullptr;
		bool flashlight = false;
		bool enabled = true;
		/// Goes up each time it's projected again
		std::uint64_t projections = 0;
		/// The client's frame when it was last projected: what the engine keeps for it is relative to that
		math::Vector3d frame;
		/// A flashlight's world to texture matrix as projected, rows
		std::array<float, 16> worldToTexture{};
	};

	/// By handle. Main thread
	const std::unordered_map<std::uint16_t, WorldShadow>& WorldShadows();

	/// ShadowInfo_t, as IShadowMgr::GetInfo gives it
	struct ShadowInfo
	{
		/// Rows: world to shadow space, x and y 0 to 1 across it, z the distance along its direction
		float worldToShadow[4][4];
		float falloffOffset;
		float maxDist;
		/// 0 to 255
		float falloffAmount;
		float texOrigin[2];
		float texSize[2];
		std::uint8_t falloffBias;
	};

	/// The engine's for a shadow. Null when it can't be asked
	const ShadowInfo* ShadowInfoOf(std::uint16_t handle);

	/// Puts a flashlight on the render context as the engine does before drawing what it lights. False when it can't
	bool SetFlashlightRenderState(std::uint16_t handle);

	/// A dlight_t that lights the world
	struct WorldLight
	{
		math::Vector3d origin;
		double radius = 0.0;
		/// Linear
		math::Vector3f color;
		/// A spotlight's, with outerAngle above 0
		math::Vector3f direction;
		float innerAngle = 0.0f;
		float outerAngle = 0.0f;
		float minLight = 0.0f;
	};

	/// The active dynamic lights that light the world. Main thread
	std::vector<WorldLight> ActiveWorldLights();

	class WorldEffectsPatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "decals, shadows and lights on the world"; }
		std::string_view Module() const override { return "engine.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
