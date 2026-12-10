#pragma once

#include "gmx/patching/site.h"

#include <cstddef>
#include <string_view>

// engine.dll's sites for the client's view of a GMX map (client_view_patch.h)

namespace gmx::engine::sites
{
	// ISpatialQuery: LeafCount, EnumerateLeavesAtPoint, InBox, InSphere, AlongRay

	/// EnumerateLeavesAtPoint: CM_PointLeafnum(point), then the enumerator
	inline constexpr Site EnumerateLeavesAtPoint = Site("CEngineBSPTree::EnumerateLeavesAtPoint")
		.InVTable("CEngineBSPTree")
		.WithSlot(Windows64, 1)
		.WithSignature(Windows64, "48 89 5C 24 08 57 48 83 EC 20 48 8B CA 49 8B D9 49 8B F8 E8 {pointLeaf:rel32}");
	inline constexpr Site EnumerateLeavesInBox = Site("CEngineBSPTree::EnumerateLeavesInBox")
		.InVTable("CEngineBSPTree")
		.WithSlot(Windows64, 2)
		.WithSignature(Windows64, "48 81 EC B8 00 00 00 48 83 3D ?? ?? ?? ?? 00 75 0A 32 C0");
	inline constexpr Site EnumerateLeavesInSphere = Site("CEngineBSPTree::EnumerateLeavesInSphere")
		.InVTable("CEngineBSPTree")
		.WithSlot(Windows64, 3)
		.WithSignature(Windows64, "48 83 EC 68 F3 0F 10 1A 41 B8 07 00 00 00");
	inline constexpr Site EnumerateLeavesAlongRay = Site("CEngineBSPTree::EnumerateLeavesAlongRay")
		.InVTable("CEngineBSPTree")
		.WithSlot(Windows64, 4)
		.WithSignature(Windows64, "48 8B C4 48 83 EC 68 80 7A 41 00");

	// CRender (g_EngineRenderer): BuildWorldLists, DrawWorldLists
	inline constexpr Site BuildWorldLists = Site("CRender::BuildWorldLists")
		.InVTable("CRender")
		.WithSlot(Windows64, 7)
		.WithSignature(Windows64, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 41 56 41 57 48 83 EC 30 0F B6 7C 24 78");
	inline constexpr Site DrawWorldLists = Site("CRender::DrawWorldLists")
		.InVTable("CRender")
		.WithSlot(Windows64, 8)
		.WithSignature(Windows64, "4C 8B 4C 24 28 48 8B CA 41 8B D0 0F 28 D3 E9");
	inline constexpr Value<int> RenderViewOriginSlot = Value<int>("CRender::ViewOrigin slot").With(Windows64, 9);

	/// R_RecursiveWorldNode (0x1800f7210 in 2026.09.17) culling a node: R_CullNode(&g_Frustum, node, &clipFlags)
	inline constexpr Site Frustum = Site("R_RecursiveWorldNode's frustum")
		.WithSignature(Windows64, "4C 8D 84 24 80 00 00 00 48 8B D3 48 8D 0D {frustum:rel32} E8 ?? ?? ?? ?? 84 C0 0F 85");
	// Frustum_t: six cplane_t, each its normal then its distance
	inline constexpr Value<std::ptrdiff_t> FrustumPlaneSize = Value<std::ptrdiff_t>("cplane_t's size").With(Windows64, 0x14);
	inline constexpr Value<std::ptrdiff_t> FrustumPlaneDistance = Value<std::ptrdiff_t>("cplane_t: dist").With(Windows64, 0xC);

	// IMaterialSystem::GetRenderContext; IMatRenderContext's AddRef, Release, MatrixMode, PushMatrix, PopMatrix,
	// Translate (R_DrawWorldLists uses them, 0x1800fdc90 in 2026.09.17)
	inline constexpr Value<int> GetRenderContextSlot = Value<int>("IMaterialSystem::GetRenderContext slot").With(Windows64, 98);
	inline constexpr Value<int> RenderContextAddRefSlot = Value<int>("IMatRenderContext::AddRef slot").With(Windows64, 0);
	inline constexpr Value<int> RenderContextReleaseSlot = Value<int>("IMatRenderContext::Release slot").With(Windows64, 1);
	inline constexpr Value<int> MatrixModeSlot = Value<int>("IMatRenderContext::MatrixMode slot").With(Windows64, 18);
	inline constexpr Value<int> PushMatrixSlot = Value<int>("IMatRenderContext::PushMatrix slot").With(Windows64, 19);
	inline constexpr Value<int> PopMatrixSlot = Value<int>("IMatRenderContext::PopMatrix slot").With(Windows64, 20);
	inline constexpr Value<int> TranslateSlot = Value<int>("IMatRenderContext::Translate slot").With(Windows64, 34);

	/// Map_VisSetup(worldmodel, count, origins, forceNoVis, flags) (0x1801e9b70 in 2026.09.17)
	inline constexpr Site VisSetup = Site("Map_VisSetup")
		.WithSignature(Windows64, "44 88 4C 24 20 56 41 54 41 55 41 56 41 57 48 83 EC 20 4C 8B 74 24 70 B8");
	/// In it, the loop over the origins: CM_PointLeafnum(origin), then its contents and cluster
	inline constexpr Site VisSetupLeaf = Site("Map_VisSetup's CM_PointLeafnum")
		.WithSignature(Windows64, "48 63 C6 48 8D 0C 40 49 8D 0C 8F E8 {pointLeaf:rel32}");

	/// CVRenderView::GetVisibleFogVolume(eye, info), forwarding to the renderer's (0x1800f6a40 in 2026.09.17)
	inline constexpr Site GetVisibleFogVolume = Site("CVRenderView::GetVisibleFogVolume")
		.InVTable("CVRenderView")
		.WithSlot(Windows64, 10)
		.WithSignature(Windows64, "48 8B CA 49 8B D0 E9 {fogVolume:rel32}");
	/// CVRenderView::SetFogVolumeState(fogVolume, useHeightFog), forwarding to R_SetFogVolumeState (0x1800f77d0 in
	/// 2026.09.17)
	inline constexpr Site SetFogVolumeState = Site("CVRenderView::SetFogVolumeState")
		.InVTable("CVRenderView")
		.WithSlot(Windows64, 30)
		.WithSignature(Windows64, "8B CA 41 0F B6 D0 E9 {setFogVolumeState:rel32}");
	/// CVRenderView::DoesBoxIntersectWaterVolume(mins, maxs, leafWaterDataID) (0x180152a80 in 2026.09.17)
	inline constexpr Site BoxInWater = Site("CVRenderView::DoesBoxIntersectWaterVolume")
		.InVTable("CVRenderView")
		.WithSlot(Windows64, 34)
		.WithSignature(Windows64, "48 83 EC 38 48 8B 05 ?? ?? ?? ?? 45 33 DB 44 89 4C 24 44");
	// VisibleFogVolumeInfo_t: fog volume, its leaf, eye in it, distance to it, its height, its material (filled in by
	// R_GetVisibleFogVolume, 0x1800f6a40 in 2026.09.17)
	inline constexpr Value<std::ptrdiff_t> FogInfoVolume = Value<std::ptrdiff_t>("VisibleFogVolumeInfo_t: m_nVisibleFogVolume")
		.With(Windows64, 0x0);
	inline constexpr Value<std::ptrdiff_t> FogInfoLeaf = Value<std::ptrdiff_t>("VisibleFogVolumeInfo_t: m_nVisibleFogVolumeLeaf")
		.With(Windows64, 0x4);
	inline constexpr Value<std::ptrdiff_t> FogInfoEyeIn = Value<std::ptrdiff_t>("VisibleFogVolumeInfo_t: m_bEyeInFogVolume")
		.With(Windows64, 0x8);
	inline constexpr Value<std::ptrdiff_t> FogInfoDistance = Value<std::ptrdiff_t>("VisibleFogVolumeInfo_t: m_flDistanceToWater")
		.With(Windows64, 0xC);
	inline constexpr Value<std::ptrdiff_t> FogInfoHeight = Value<std::ptrdiff_t>("VisibleFogVolumeInfo_t: m_flWaterHeight")
		.With(Windows64, 0x10);
	inline constexpr Value<std::ptrdiff_t> FogInfoMaterial = Value<std::ptrdiff_t>("VisibleFogVolumeInfo_t: m_pFogVolumeMaterial")
		.With(Windows64, 0x18);

	/// CEngineClient::IsSkyboxVisibleFromPoint
	inline constexpr Site SkyboxVisible = Site("CEngineClient::IsSkyboxVisibleFromPoint")
		.InVTable("CEngineClient")
		.WithSlot(Windows64, 92)
		.WithSignature(Windows64, "48 83 EC 28 48 8B 05 ?? ?? ?? ?? 80 78 49 01 74 ?? 48 8B CA E8");

	// WorldListInfo_t: view fog volume, leaf count, leaves (LeafIndex_t), their fog volumes (LeafFogVolume_t)
	inline constexpr Value<std::ptrdiff_t> WorldListLeafCount = Value<std::ptrdiff_t>("WorldListInfo_t: m_LeafCount")
		.With(Windows64, 0x4);
	inline constexpr Value<std::ptrdiff_t> WorldListLeaves = Value<std::ptrdiff_t>("WorldListInfo_t: m_pLeafList")
		.With(Windows64, 0x8);
	inline constexpr Value<std::ptrdiff_t> WorldListLeafFog = Value<std::ptrdiff_t>("WorldListInfo_t: m_pLeafFogVolume")
		.With(Windows64, 0x10);

	// Ray_t, as CEngineBSPTree::EnumerateLeavesAlongRay takes it (its size is the .cpp's RaySize: a buffer's)
	inline constexpr Value<std::ptrdiff_t> LeafRayStart = Value<std::ptrdiff_t>("Ray_t: m_Start").With(Windows64, 0x0);
	inline constexpr Value<std::ptrdiff_t> LeafRayDelta = Value<std::ptrdiff_t>("Ray_t: m_Delta").With(Windows64, 0x10);
	inline constexpr Value<std::ptrdiff_t> LeafRayExtents = Value<std::ptrdiff_t>("Ray_t: m_Extents").With(Windows64, 0x30);

	/// R_DrawWorldLists drawing the sky with DRAWWORLDLISTS_DRAW_SKYBOX only if the list saw sky
	inline constexpr Site SkyVisible = Site("R_DrawWorldLists' sky test")
		.WithSignature(Windows64, "41 F6 C6 10 0F 84 ?? ?? ?? ?? 41 80 BC 24 {skyVisible:i32} 00");
	/// and then R_DrawSkyBox(zFar, 0x3f) (0x180101470 in 2026.09.17), called from two places right after: every match is
	/// checked, so it's a pattern rather than a site
	inline constexpr Value<std::string_view> DrawSkyBoxCall = Value<std::string_view>("R_DrawWorldLists' R_DrawSkyBox call")
		.With(Windows64, "BA 3F 00 00 00 E8");
}
