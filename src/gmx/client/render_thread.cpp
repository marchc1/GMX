#include "gmx/client/render_thread.h"

#include "gmx/client/render_thread_sites.h"
#include "gmx/log.h"
#include "gmx/platform/d3d9_device_patch.h"

#include <windows.h>
#include <d3d9.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>

namespace gmx::client
{
	namespace
	{
		constexpr const char* MaterialSystemVersion = "VMaterialSystem080";

		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return (*reinterpret_cast<Fn**>(object))[slot];
		}

		enum class QueueKind
		{
			Queued,
			Immediate,
			Unknown,
		};

		/// What the context's GetCallQueue is: lea rax, [rcx + x]; ret, or xor eax, eax; ret
		QueueKind KindOf(void* context, int getCallQueueSlot)
		{
			const auto* code = static_cast<const std::uint8_t*>((*reinterpret_cast<void***>(context))[getCallQueueSlot]);
			if (code[0] == 0x48 && code[1] == 0x8D && ((code[2] == 0x81 && code[7] == 0xC3) || (code[2] == 0x41 && code[4] == 0xC3)))
				return QueueKind::Queued;
			if (code[0] == 0x33 && code[1] == 0xC0 && code[2] == 0xC3)
				return QueueKind::Immediate;
			return QueueKind::Unknown;
		}

		/// The device's state around the work. Render thread
		void Run(const std::function<void(IDirect3DDevice9& device)>& work)
		{
			auto* device = static_cast<IDirect3DDevice9*>(platform::GameDevice());
			if (!device)
				return;
			thread_local IDirect3DStateBlock9* saved = nullptr;
			if (!saved && FAILED(device->CreateStateBlock(D3DSBT_ALL, &saved)))
				return;
			saved->Capture();
			work(*device);
			device->SetStreamSourceFreq(0, 1);
			device->SetStreamSourceFreq(1, 1);
			saved->Apply();
		}

		/// A CFunctor: AddRef, Release, its destructor, then operator(), which lets go of the queue's reference once it has
		/// run. The destructor's slot runs it too, never called
		struct QueuedWork
		{
			const void* const* table;
			/// CFunctor::m_nUserID, which the queue may write
			unsigned userId = 0;
			std::atomic<int> references{1};
			std::function<void(IDirect3DDevice9& device)> work;
			/// Run as it is, without the device
			std::function<void()> plain;

			static int AddRef(QueuedWork* self) { return ++self->references; }
			static int Release(QueuedWork* self)
			{
				int left = --self->references;
				if (left == 0)
					delete self;
				return left;
			}
			static void Call(QueuedWork* self)
			{
				if (self->plain)
					self->plain();
				else
					Run(self->work);
				Release(self);
			}
			static const void* const Table[4];
		};
		const void* const QueuedWork::Table[4] = {reinterpret_cast<const void*>(&QueuedWork::AddRef),
			reinterpret_cast<const void*>(&QueuedWork::Release), reinterpret_cast<const void*>(&QueuedWork::Call),
			reinterpret_cast<const void*>(&QueuedWork::Call)};

		using QueueFn = void (*)(void* queue, QueuedWork* functor);

		struct State
		{
			void* materials = nullptr;
			QueueFn queue = nullptr;
			/// From render_thread_sites.h, -1 where not known
			int getRenderContextSlot = -1;
			int getCallQueueSlot = -1;
			bool checked = false;
			bool broken = false;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		bool Ready(State& state)
		{
			if (state.checked)
				return !state.broken;
			auto* module = reinterpret_cast<std::uint8_t*>(GetModuleHandleA("materialsystem.dll"));
			if (!module)
				return false;
			state.checked = true;
			using CreateInterfaceFn = void* (*)(const char* name, int* code);
			auto create = reinterpret_cast<CreateInterfaceFn>(GetProcAddress(reinterpret_cast<HMODULE>(module), "CreateInterface"));
			state.materials = create ? create(MaterialSystemVersion, nullptr) : nullptr;
			auto headers = module + *reinterpret_cast<const std::int32_t*>(module + 0x3c);
			auto size = *reinterpret_cast<const std::uint32_t*>(headers + 0x50);
			std::span<const std::byte> image(reinterpret_cast<const std::byte*>(module), size);
			if (auto found = sites::QueueFunctor.ResolveIn(image))
				state.queue = reinterpret_cast<QueueFn>(found->Address());
			auto getRenderContext = sites::GetRenderContextSlot.Get();
			auto getCallQueue = sites::GetCallQueueSlot.Get();
			state.getRenderContextSlot = getRenderContext.value_or(-1);
			state.getCallQueueSlot = getCallQueue.value_or(-1);
			bool slots = getRenderContext && getCallQueue;
			state.broken = !state.materials || !state.queue || !slots;
			if (state.broken)
				Log::Error("render thread: materialsystem.dll isn't the build GMX knows ({} {}{}), nothing is drawn on its device",
					state.materials ? "found" : "no material system", state.queue ? "" : "and no call queue function",
					slots ? "" : " and no slots for this build");
			return !state.broken;
		}
	}

	namespace
	{
		bool Queue(std::function<void(IDirect3DDevice9& device)> work, std::function<void()> plain)
		{
			auto& state = Current();
			if (!platform::GameDevice() || !Ready(state))
				return false;
			auto* context = Virtual<void* (*)(void*)>(state.materials, state.getRenderContextSlot)(state.materials);
			if (!context)
				return false;
			switch (KindOf(context, state.getCallQueueSlot))
			{
			case QueueKind::Immediate:
				if (plain)
					plain();
				else
					Run(work);
				return true;
			case QueueKind::Queued:
				if (auto* queue = Virtual<void* (*)(void*)>(context, state.getCallQueueSlot)(context))
				{
					state.queue(queue, new QueuedWork{QueuedWork::Table, 0, 1, std::move(work), std::move(plain)});
					return true;
				}
				return false;
			case QueueKind::Unknown:
				break;
			}
			if (!state.broken)
			{
				state.broken = true;
				Log::Error("render thread: the render context's GetCallQueue isn't at slot {}, nothing is drawn on its device", state.getCallQueueSlot);
			}
			return false;
		}
	}

	bool OnRenderThread(std::function<void(IDirect3DDevice9& device)> work)
	{
		return Queue(std::move(work), {});
	}

	bool QueueOnRenderThread(std::function<void()> work)
	{
		return Queue({}, std::move(work));
	}
}
