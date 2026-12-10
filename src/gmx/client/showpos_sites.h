#pragma once

#include "gmx/patching/site.h"

// vguimatsurface.dll's sites for cl_showpos in the world (showpos_patch.h)

namespace gmx::client::sites
{
	/// IMatSystemSurface::DrawColoredText(font, x, y, r, g, b, a, format, ...), which CFPSPanel::Paint draws with
	inline constexpr Site DrawColoredText = Site("CMatSystemSurface::DrawColoredText")
		.InVTable("CMatSystemSurface")
		.WithSlot(Windows64, 169);
}
