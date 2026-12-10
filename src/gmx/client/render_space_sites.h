#pragma once

#include "gmx/patching/site.h"

// materialsystem.dll's render context slots and site for the view's fog (render_space.h)

namespace gmx::client::sites
{
	// IMatRenderContext. The queued context (CMatQueuedRenderContext, materialsystem.dll vtable at rva 0xafff8 in
	// 2026.09.17) answers from its own copy of what the client set: GetFogMode 0x180031860, GetFogColor 0x180031800,
	// GetFogDistances 0x180031820, GetToneMappingScaleLinear 0x180037bb0 (1 1 1 without HDR)
	inline constexpr Value<int> GetFogModeSlot = Value<int>("IMatRenderContext::GetFogMode slot").With(Windows64, 45);
	inline constexpr Value<int> GetFogColorSlot = Value<int>("IMatRenderContext::GetFogColor slot").With(Windows64, 50);
	inline constexpr Value<int> GetFogDistancesSlot = Value<int>("IMatRenderContext::GetFogDistances slot").With(Windows64, 137);
	inline constexpr Value<int> GetToneMappingScaleLinearSlot =
		Value<int>("IMatRenderContext::GetToneMappingScaleLinear slot").With(Windows64, 152);
	inline constexpr Value<int> FogMaxDensitySlot = Value<int>("IMatRenderContext::FogMaxDensity slot").With(Windows64, 165);

	/// There's no getter for the fog's max density. The queued FogMaxDensity (0x180031330 in 2026.09.17) keeps it with
	/// movss [rcx + at], xmm1 after the call queue's two loads, and at is read from there. The immediate context forwards
	/// it to the shader API instead, so it's taken as 1 there. Checked at the context's FogMaxDensitySlot
	inline constexpr Site FogMaxDensity = Site("CMatQueuedRenderContext::FogMaxDensity")
		.WithSignature(Windows64, "F3 0F 11 89 {at:i32}", 14);
}
