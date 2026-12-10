#pragma once

#include "gmx/client/level_renderer_sites.h"
#include "gmx/client/render_space_sites.h"
#include "gmx/patching/site.h"

// materialsystem.dll's render context slots for the sea's water and fog (sea_water.h). FindMaterial, GetRenderContext,
// the material's AddRef, BeginRender and EndRender are level_renderer_sites.h's, FogMaxDensity render_space_sites.h's

namespace gmx::client::sites
{
	// IMatRenderContext (CMatQueuedRenderContext's in materialsystem.dll in 2026.09.17): FogMode 0x1800313a0, FogStart
	// 0x180031410, FogEnd 0x1800312c0, SetFogZ 0x180033480, FogColor3fv 0x1800311a0, FogMaxDensity 0x180031330
	inline constexpr Value<int> FogModeSlot = Value<int>("IMatRenderContext::FogMode slot").With(Windows64, 41);
	inline constexpr Value<int> FogStartSlot = Value<int>("IMatRenderContext::FogStart slot").With(Windows64, 42);
	inline constexpr Value<int> FogEndSlot = Value<int>("IMatRenderContext::FogEnd slot").With(Windows64, 43);
	inline constexpr Value<int> SetFogZSlot = Value<int>("IMatRenderContext::SetFogZ slot").With(Windows64, 44);
	inline constexpr Value<int> FogColor3fvSlot = Value<int>("IMatRenderContext::FogColor3fv slot").With(Windows64, 47);
}
