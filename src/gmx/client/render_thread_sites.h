#pragma once

#include "gmx/client/level_renderer_sites.h"
#include "gmx/patching/site.h"

// materialsystem.dll's site and slot for running work on the render thread (render_thread.h). GetRenderContext is
// level_renderer_sites.h's

namespace gmx::client::sites
{
	/// IMatRenderContext::GetCallQueue. In GMod's CMatQueuedRenderContext it gives m_queue, the CMatCallQueue itself
	/// (lea rax, [rcx + 0x2b0] at materialsystem.dll 0x18001ce20 in 2026.09.17 (10175) as Steam updated it on 2026-12-03),
	/// not an ICallQueue. The immediate context gives null
	inline constexpr Value<int> GetCallQueueSlot = Value<int>("IMatRenderContext::GetCallQueue slot").With(Windows64, 145);

	/// CMatCallQueue::QueueFunctorInternal(queue, functor), materialsystem.dll 0x180011430 in 2026.09.17 (10175) as Steam
	/// updated it on 2026-12-03: appends the functor to the queue's list, keeping the reference it's given. Found by how it
	/// starts, the only function in the module that starts so.
	/// The render thread runs each at slot 3 and never releases it (0x18002ffb6: call [rax + 0x18], then the next
	/// element, then the list is emptied). Its own functors live in the queue's memory stack
	inline constexpr Site QueueFunctor = Site("CMatCallQueue::QueueFunctorInternal")
		.WithSignature(Windows64, "48 83 EC 28 4C 8B 41 10 4C 8D 49 10");
}
