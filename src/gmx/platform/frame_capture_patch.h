#pragma once

#include "gmx/patching/patch.h"

// For test runs of the game client in the background (-gmx_background): the window is off screen, so nothing outside
// the game can see what it draws. When gmx_capture.request appears next to gmx.dll, the next frame's back buffer is
// written as a BMP, to the path the request holds or gmx_capture.bmp beside it, and the request is deleted.
// No screenshot command, so no sound and nothing in Steam

namespace gmx::platform
{
	class FrameCapturePatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "d3d9 frame capture"; }
		std::string_view Module() const override { return "d3d9.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
