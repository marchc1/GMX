#pragma once

#include "gmx/patching/patch.h"

#include <functional>

// The game's D3D9 device, the one shaderapidx9 makes, from when it's made. Its resets are counted, and the textures it
// makes on a thread can be watched.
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

	/// How many times the game's device has been reset, as a new video mode does, which remakes the render targets. Any
	/// thread
	int DeviceResets();

	/// Calls make, passing each IDirect3DTexture9 the game's device makes meanwhile on this thread to seen. Any thread
	void WatchTexturesMade(const std::function<void()>& make, const std::function<void(void* texture)>& seen);

	/// Counts what the game's device makes on this thread while it's alive under name, a literal, in the memory tally
	class DeviceMemoryTag
	{
	public:
		explicit DeviceMemoryTag(const char* name);
		~DeviceMemoryTag();
		DeviceMemoryTag(const DeviceMemoryTag&) = delete;
		DeviceMemoryTag& operator=(const DeviceMemoryTag&) = delete;

	private:
		const char* outer_;
	};

	/// Logs the process's memory and what the game device's buffers, textures and surfaces still alive take, by tag and
	/// the biggest kinds. Any thread
	void LogDeviceMemory();
}
