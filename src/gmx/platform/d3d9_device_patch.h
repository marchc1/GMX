#pragma once

#include "gmx/patching/patch.h"

// The game's D3D9 device, the one shaderapidx9 makes, from when it's made.
// With capture, for test runs of the game client in the background (-gmx_background): the window is off screen, so
// nothing outside the game can see what it draws. When gmx_capture.request appears next to gmx.dll, the next frame's back
// buffer is written as a BMP, to the path the request holds or gmx_capture.bmp beside it, and the request is deleted.
// No screenshot command, so no sound and nothing in Steam

namespace gmx::platform
{
	class D3D9DevicePatch final : public Patch
	{
	public:
		explicit D3D9DevicePatch(bool capture) : capture_(capture) {}

		std::string_view Name() const override { return "d3d9 device"; }
		std::string_view Module() const override { return "d3d9.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;

	private:
		bool capture_;
	};

	/// The game's IDirect3DDevice9, null until it's made. Any thread
	void* GameDevice();
}
