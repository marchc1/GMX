#pragma once

#include <functional>

struct IDirect3DDevice9;

// Work on the game's D3D9 device at the point of the frame it's asked for. The material system usually runs queued, on a
// thread of its own: the work goes on its call queue and runs there in order with the frame's other drawing. Run at
// once when the material system isn't queued. The device's state is put back as it was afterwards

namespace gmx::client
{
	/// Main thread, while a view is drawn. False when it can't be: no device yet, or the material system's call queue
	/// isn't what this build of GMX knows
	bool OnRenderThread(std::function<void(IDirect3DDevice9& device)> work);
	/// Work that leaves the device alone, in order with the frame's drawing the same way, with nothing put back after it
	bool QueueOnRenderThread(std::function<void()> work);
}
