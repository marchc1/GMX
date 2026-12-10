#pragma once

#include "gmx/patching/site.h"

// client.dll's sites for the far and near planes (far_plane_patch.h)

namespace gmx::client::sites
{
	/// IViewRender::GetZNear: movss xmm0, [VIEW_NEARZ]; ret (client.dll 0x1802f3530 in 2026.12.03)
	inline constexpr Site GetZNear = Site("CViewRender::GetZNear")
		.InVTable("CViewRender")
		.WithSlot(Windows64, 27)
		.WithSignature(Windows64, "F3 0F 10 05 ?? ?? ?? ?? C3");

	/// IViewRender::GetZFar
	inline constexpr Site GetZFar = Site("CViewRender::GetZFar")
		.InVTable("CViewRender")
		.WithSlot(Windows64, 28)
		.WithSignature(Windows64, "48 83 EC 38 48 8B 05 ?? ?? ?? ?? 48 8B 50 78 48 8D 48 78 48 85 D2");

	/// IClientRenderable::GetRenderBoundsWorldspace (client.dll 0x1801b5230 in 2026.12.03)
	inline constexpr Value<int> RenderBoundsWorldspaceSlot = Value<int>("IClientRenderable::GetRenderBoundsWorldspace's slot")
		.With(Windows64, 21);
}
