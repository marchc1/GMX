#pragma once

#include "gmx/patching/patch.h"

#include <functional>

// The game's D3D9 device, the one shaderapidx9 makes, from when it's made. With DXVK loaded (-gmx_dxvk), shaderapidx9's
// Direct3DCreate9 calls go to it, and the rest of the game, Chromium's browser among them, keeps the system's D3D9.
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

	/// How many times the game's device has been reset, which loses what its render targets held. Any thread
	int DeviceResets();

	/// work runs with the game's IDirect3DDevice9 on the render thread just before each frame is shown. Only before the
	/// device is made
	void BeforePresent(std::function<void(void* device)> work);
}
