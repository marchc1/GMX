#pragma once

#include "gmx/patching/site.h"

// engine.dll's sites for decals and shadows on a GMX map (world_effects_patch.h), as in 2026.09.17

namespace gmx::client::sites
{
	// IVEfx (CVEfx), "VEngineEffects001". DecalShoot calls DecalColorShoot through the vtable with white (engine.dll
	// 0x1801445f8), so that one has every decal

	inline constexpr Site DecalColorShoot = Site("CVEfx::DecalColorShoot")
		.InVTable("CVEfx")
		.WithSlot(Windows64, 2);

	inline constexpr Site PlayerDecalShoot = Site("CVEfx::PlayerDecalShoot")
		.InVTable("CVEfx")
		.WithSlot(Windows64, 3);

	inline constexpr Value<int> GetActiveDLightsSlot = Value<int>("IVEfx::GetActiveDLights's slot").With(Windows64, 6);
	inline constexpr Value<int> DecalNameFromIndexSlot = Value<int>("IVEfx::DecalNameFromIndex's slot").With(Windows64, 7);

	// IShadowMgr (CShadowMgr), "VEngineShadowMgr002". CreateShadow jumps to CreateShadowEx through the vtable
	// (engine.dll 0x18014acb0)

	inline constexpr Site DestroyShadow = Site("CShadowMgr::DestroyShadow")
		.InVTable("CShadowMgr")
		.WithSlot(Windows64, 1);

	inline constexpr Site SetShadowMaterial = Site("CShadowMgr::SetShadowMaterial")
		.InVTable("CShadowMgr")
		.WithSlot(Windows64, 2);

	inline constexpr Site ProjectShadow = Site("CShadowMgr::ProjectShadow")
		.InVTable("CShadowMgr")
		.WithSlot(Windows64, 3);

	inline constexpr Site ProjectFlashlight = Site("CShadowMgr::ProjectFlashlight")
		.InVTable("CShadowMgr")
		.WithSlot(Windows64, 4);

	inline constexpr Site EnableShadow = Site("CShadowMgr::EnableShadow")
		.InVTable("CShadowMgr")
		.WithSlot(Windows64, 14);

	inline constexpr Site CreateShadowEx = Site("CShadowMgr::CreateShadowEx")
		.InVTable("CShadowMgr")
		.WithSlot(Windows64, 19);

	/// GetInfo(handle): the handle's Shadow_t, 0x160 bytes each, which starts with its ShadowInfo_t (0x18014c9e0)
	inline constexpr Value<int> GetInfoSlot = Value<int>("IShadowMgr::GetInfo's slot").With(Windows64, 5);
	inline constexpr Value<int> SetFlashlightRenderStateSlot = Value<int>("IShadowMgr::SetFlashlightRenderState's slot").With(Windows64, 22);
}
