#pragma once

#include "gmx/patching/site.h"

#include <cstddef>
#include <string_view>

// materialsystem.dll's interface slots and engine.dll's mat_fullbright site for the level renderer (level_renderer.h)

namespace gmx::client::sites
{
	// Slots in 2026.09.17

	// IMaterialSystem
	inline constexpr Value<int> FindMaterialSlot = Value<int>("IMaterialSystem::FindMaterial slot").With(Windows64, 71);
	inline constexpr Value<int> GetRenderContextSlot = Value<int>("IMaterialSystem::GetRenderContext slot").With(Windows64, 98);
	/// CreateNamedTextureFromBitsEx(name, group, width, height, mips, format, size, bits, flags), which copies the bits
	inline constexpr Value<int> CreateTextureFromBitsSlot =
		Value<int>("IMaterialSystem::CreateNamedTextureFromBitsEx slot").With(Windows64, 127);
	/// CreateNamedRenderTargetTextureEx(name, width, height, RenderTargetSizeMode_t, format, MaterialRenderTargetDepth_t,
	/// texture flags, render target flags). Made 2048 square in 2026.09.17 as Steam updated it on 2026-12-03
	inline constexpr Value<int> CreateRenderTargetSlot =
		Value<int>("IMaterialSystem::CreateNamedRenderTargetTextureEx slot").With(Windows64, 85);
	// IMaterialSystemHardwareConfig
	inline constexpr Value<int> GetHdrTypeSlot = Value<int>("IMaterialSystemHardwareConfig::GetHDRType slot").With(Windows64, 54);
	// IMatRenderContext, which GMod builds without IRefCounted
	inline constexpr Value<int> BeginRenderSlot = Value<int>("IMatRenderContext::BeginRender slot").With(Windows64, 0);
	inline constexpr Value<int> EndRenderSlot = Value<int>("IMatRenderContext::EndRender slot").With(Windows64, 1);
	inline constexpr Value<int> BindSlot = Value<int>("IMatRenderContext::Bind slot").With(Windows64, 7);
	inline constexpr Value<int> BindLightmapPageSlot = Value<int>("IMatRenderContext::BindLightmapPage slot").With(Windows64, 8);
	/// ClearBuffers(color, depth, stencil): the render target's size, then IShaderAPI +0x320 (materialsystem.dll
	/// 0x180034c50 in 2026.09.17 as Steam updated it on 2026-12-03)
	inline constexpr Value<int> ClearBuffersSlot = Value<int>("IMatRenderContext::ClearBuffers slot").With(Windows64, 10);
	inline constexpr Value<int> MatrixModeSlot = Value<int>("IMatRenderContext::MatrixMode slot").With(Windows64, 18);
	inline constexpr Value<int> PushMatrixSlot = Value<int>("IMatRenderContext::PushMatrix slot").With(Windows64, 19);
	inline constexpr Value<int> PopMatrixSlot = Value<int>("IMatRenderContext::PopMatrix slot").With(Windows64, 20);
	/// LoadMatrix(const VMatrix&), and GetMatrix(mode, VMatrix*), which copies the stack's top (0x1800377e0)
	inline constexpr Value<int> LoadMatrixSlot = Value<int>("IMatRenderContext::LoadMatrix slot").With(Windows64, 22);
	inline constexpr Value<int> GetMatrixSlot = Value<int>("IMatRenderContext::GetMatrix slot").With(Windows64, 28);
	inline constexpr Value<int> TranslateSlot = Value<int>("IMatRenderContext::Translate slot").With(Windows64, 34);
	inline constexpr Value<int> CreateStaticMeshSlot = Value<int>("IMatRenderContext::CreateStaticMesh slot").With(Windows64, 52);
	inline constexpr Value<int> DestroyStaticMeshSlot = Value<int>("IMatRenderContext::DestroyStaticMesh slot").With(Windows64, 53);
	/// Binds the texture as lightmap page -3, the user's
	inline constexpr Value<int> BindLightmapTextureSlot = Value<int>("IMatRenderContext::BindLightmapTexture slot").With(Windows64, 108);
	/// PushCustomClipPlane(const float plane[4]) and PopCustomClipPlane, as Lua's render.PushCustomClipPlane calls them
	/// (+0x3e8 and +0x3f0 from client.dll 0x1800c0540 and 0x1800c0280): what's on the plane's front, normal . point at
	/// least its distance, is kept
	inline constexpr Value<int> PushCustomClipPlaneSlot = Value<int>("IMatRenderContext::PushCustomClipPlane slot").With(Windows64, 125);
	inline constexpr Value<int> PopCustomClipPlaneSlot = Value<int>("IMatRenderContext::PopCustomClipPlane slot").With(Windows64, 126);
	/// EnableClipping(bool), which gives back what it was, as render.EnableClipping calls it (+0x440 from client.dll
	/// 0x1800bef60)
	inline constexpr Value<int> EnableClippingSlot = Value<int>("IMatRenderContext::EnableClipping slot").With(Windows64, 136);
	/// OverrideAlphaWriteEnable and OverrideColorWriteEnable(override, enable), as render.OverrideAlphaWriteEnable and
	/// render.OverrideColorWriteEnable call them (+0x5f8 and +0x600 from client.dll 0x1800bffe0 and 0x1800c00e0)
	inline constexpr Value<int> OverrideAlphaWriteSlot = Value<int>("IMatRenderContext::OverrideAlphaWriteEnable slot").With(Windows64, 191);
	inline constexpr Value<int> OverrideColorWriteSlot = Value<int>("IMatRenderContext::OverrideColorWriteEnable slot").With(Windows64, 192);
	/// DepthRange(near, far) and GetViewport(x, y, width, height)
	inline constexpr Value<int> DepthRangeSlot = Value<int>("IMatRenderContext::DepthRange slot").With(Windows64, 9);
	inline constexpr Value<int> GetViewportSlot = Value<int>("IMatRenderContext::GetViewport slot").With(Windows64, 37);
	/// SetFlashlightMode(bool) and SetFlashlightStateEx(state, worldToTexture, depth texture)
	inline constexpr Value<int> SetFlashlightModeSlot = Value<int>("IMatRenderContext::SetFlashlightMode slot").With(Windows64, 81);
	inline constexpr Value<int> SetFlashlightStateExSlot = Value<int>("IMatRenderContext::SetFlashlightStateEx slot").With(Windows64, 133);
	/// SetScissorRect(left, top, right, bottom, enable), as render.SetScissorRect calls it (+0x4e0 from client.dll
	/// 0x1800c1790)
	inline constexpr Value<int> SetScissorRectSlot = Value<int>("IMatRenderContext::SetScissorRect slot").With(Windows64, 156);
	// IMaterial
	inline constexpr Value<int> MappingWidthSlot = Value<int>("IMaterial::GetMappingWidth slot").With(Windows64, 4);
	inline constexpr Value<int> MappingHeightSlot = Value<int>("IMaterial::GetMappingHeight slot").With(Windows64, 5);
	inline constexpr Value<int> MaterialAddRefSlot = Value<int>("IMaterial::IncrementReferenceCount slot").With(Windows64, 12);
	inline constexpr Value<int> MaterialReleaseSlot = Value<int>("IMaterial::DecrementReferenceCount slot").With(Windows64, 13);
	inline constexpr Value<int> IsTranslucentSlot = Value<int>("IMaterial::IsTranslucent slot").With(Windows64, 17);
	inline constexpr Value<int> IsAlphaTestedSlot = Value<int>("IMaterial::IsAlphaTested slot").With(Windows64, 18);
	inline constexpr Value<int> VertexFormatSlot = Value<int>("IMaterial::GetVertexFormat slot").With(Windows64, 20);
	inline constexpr Value<int> GetPropertyFlagSlot = Value<int>("IMaterial::GetPropertyFlag slot").With(Windows64, 32);
	// ITexture
	inline constexpr Value<int> TextureReleaseSlot = Value<int>("ITexture::DecrementReferenceCount slot").With(Windows64, 11);
	/// ITexture::DeleteIfUnreferenced (materialsystem.dll 0x18003d400 in 2026.09.17). DecrementReferenceCount only
	/// removes a texture made with flag 0x100000, so a released page stays without this
	inline constexpr Value<int> TextureDeleteIfUnreferencedSlot = Value<int>("ITexture::DeleteIfUnreferenced slot").With(Windows64, 25);
	/// CTexture's reference count, as both of those read it
	inline constexpr Value<std::ptrdiff_t> TextureCountOffset = Value<std::ptrdiff_t>("CTexture reference count offset").With(Windows64, 0x20);

	/// What the engine prints before it sets mat_fullbright 1 for a map without lighting data
	inline constexpr Value<std::string_view> LevelUnlitMessage =
		Value<std::string_view>("\"Level unlit\" message").With(Windows64, "Level unlit, setting 'mat_fullbright 1'\n");
	/// How far past the lea of that message the lea of mat_fullbright is looked for
	inline constexpr Value<std::ptrdiff_t> FullbrightReach = Value<std::ptrdiff_t>("mat_fullbright lea reach").With(Windows64, 0x40);
	/// lea rcx, mat_fullbright, then call ConVar::SetValue(int) (engine.dll 0x1800f05b2 in 2026.12.03): checked at each place
	/// after the message's lea, the first that fits is it
	inline constexpr Site FullbrightConVar = Site("lea rcx, mat_fullbright").WithSignature(Windows64, "48 8D 0D {convar:rel32}");
}
