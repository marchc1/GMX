#include "gmx/platform/watchpoints.h"

#include <atomic>
#include <format>
#include <utility>
#include <windows.h>

namespace gmx::platform
{
	namespace
	{
		constexpr std::size_t HitCapacity = 256;

		struct State
		{
			PVOID handler = nullptr;
			DWORD thread = 0;
			std::array<std::uintptr_t, WriteWatchpoints::Slots> addresses{};
			std::uint64_t control = 0;
			// slots whose hits are recorded
			std::atomic<std::uint32_t> recording = 0;
			// slots that may be live in the CPU. Changing a register can itself trap, on a stale address
			std::atomic<std::uint32_t> live = 0;

			// written by the exception handler, read on the same thread
			std::array<WatchHit, HitCapacity> hits{};
			std::atomic<std::size_t> written = 0;
			std::size_t read = 0;
			std::atomic<std::size_t> dropped = 0;
		};

		State state;
		std::atomic<bool> installed = false;

		std::uint64_t LengthBits(std::size_t length)
		{
			switch (length)
			{
			case 1: return 0b00;
			case 2: return 0b01;
			case 4: return 0b11;
			default: return 0b10;
			}
		}

		std::uint64_t SlotControl(int slot, std::size_t length)
		{
			constexpr std::uint64_t Write = 0b01;
			auto enable = std::uint64_t{1} << (slot * 2);
			auto kind = (Write | (LengthBits(length) << 2)) << (16 + slot * 4);
			return enable | kind;
		}

		std::uint64_t SlotMask(int slot)
		{
			return (std::uint64_t{0b11} << (slot * 2)) | (std::uint64_t{0b1111} << (16 + slot * 4));
		}

		std::expected<void, std::string> Apply()
		{
			if (GetCurrentThreadId() != state.thread)
				return std::unexpected("watchpoints changed from another thread");

			CONTEXT context{};
			context.ContextFlags = CONTEXT_DEBUG_REGISTERS;
			context.Dr0 = state.addresses[0];
			context.Dr1 = state.addresses[1];
			context.Dr2 = state.addresses[2];
			context.Dr3 = state.addresses[3];
			context.Dr7 = state.control;
			if (!SetThreadContext(GetCurrentThread(), &context))
				return std::unexpected(std::format("SetThreadContext failed ({})", GetLastError()));
			return {};
		}

		// Plain data only, so it can sit under __try
		std::size_t Unwind(const CONTEXT& trapped, std::uintptr_t* frames, std::size_t capacity)
		{
			CONTEXT context = trapped;
			std::size_t depth = 0;
			__try
			{
				while (depth < capacity && context.Rip)
				{
					frames[depth++] = context.Rip;

					DWORD64 imageBase = 0;
					auto function = RtlLookupFunctionEntry(context.Rip, &imageBase, nullptr);
					if (!function)
					{
						// leaf function
						context.Rip = *reinterpret_cast<const DWORD64*>(context.Rsp);
						context.Rsp += sizeof(DWORD64);
						continue;
					}

					PVOID handlerData = nullptr;
					DWORD64 establisher = 0;
					RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, context.Rip, function, &context, &handlerData,
						&establisher, nullptr);
				}
			}
			__except (EXCEPTION_EXECUTE_HANDLER)
			{
			}
			return depth;
		}

		void Record(int slot, const CONTEXT& context)
		{
			auto index = state.written.load(std::memory_order_relaxed);
			if (index - state.read >= HitCapacity)
			{
				state.dropped.fetch_add(1, std::memory_order_relaxed);
				return;
			}

			auto& hit = state.hits[index % HitCapacity];
			hit.slot = slot;
			hit.frames = {};
			hit.depth = Unwind(context, hit.frames.data(), hit.frames.size());
			state.written.store(index + 1, std::memory_order_release);
		}

		LONG CALLBACK OnException(EXCEPTION_POINTERS* exception)
		{
			if (exception->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP)
				return EXCEPTION_CONTINUE_SEARCH;

			auto context = exception->ContextRecord;
			auto ours = context->Dr6 & (state.live.load() | state.recording.load());
			if (!ours)
				return EXCEPTION_CONTINUE_SEARCH;

			auto recorded = ours & state.recording.load();
			for (int slot = 0; slot < WriteWatchpoints::Slots; ++slot)
			{
				if (recorded & (1ull << slot))
					Record(slot, *context);
			}

			context->Dr6 &= ~0xFull;
			return EXCEPTION_CONTINUE_EXECUTION;
		}
	}

	std::expected<WriteWatchpoints, std::string> WriteWatchpoints::Install()
	{
		if (installed.exchange(true))
			return std::unexpected("watchpoints are already installed");

		// hits the last set recorded and nobody took
		state.read = state.written.load();
		state.dropped = 0;
		state.thread = GetCurrentThreadId();
		state.handler = AddVectoredExceptionHandler(1, &OnException);
		if (!state.handler)
		{
			installed = false;
			return std::unexpected("AddVectoredExceptionHandler failed");
		}

		WriteWatchpoints watchpoints;
		watchpoints.owner_ = true;
		return watchpoints;
	}

	WriteWatchpoints::~WriteWatchpoints()
	{
		if (!owner_)
			return;

		for (int slot = 0; slot < Slots; ++slot)
			(void)Clear(slot);
		RemoveVectoredExceptionHandler(state.handler);
		state.handler = nullptr;
		installed = false;
	}

	WriteWatchpoints::WriteWatchpoints(WriteWatchpoints&& other) noexcept
		: owner_(std::exchange(other.owner_, false))
	{
	}

	std::expected<void, std::string> WriteWatchpoints::Watch(int slot, const void* address, std::size_t length)
	{
		auto at = reinterpret_cast<std::uintptr_t>(address);
		if (slot < 0 || slot >= Slots)
			return std::unexpected(std::format("no watchpoint slot {}", slot));
		if ((length != 1 && length != 2 && length != 4 && length != 8) || at % length != 0)
			return std::unexpected(std::format("can't watch {} bytes at {:#x}", length, at));

		state.recording &= ~(1u << slot);
		state.live |= 1u << slot;
		state.addresses[slot] = at;
		state.control = (state.control & ~SlotMask(slot)) | SlotControl(slot, length);
		if (auto applied = Apply(); !applied)
			return applied;

		state.recording |= 1u << slot;
		return {};
	}

	std::expected<void, std::string> WriteWatchpoints::Clear(int slot)
	{
		if (slot < 0 || slot >= Slots)
			return std::unexpected(std::format("no watchpoint slot {}", slot));

		state.recording &= ~(1u << slot);
		state.addresses[slot] = 0;
		state.control &= ~SlotMask(slot);
		if (auto applied = Apply(); !applied)
			return applied;

		state.live &= ~(1u << slot);
		return {};
	}

	std::vector<WatchHit> WriteWatchpoints::TakeHits()
	{
		auto written = state.written.load(std::memory_order_acquire);
		std::vector<WatchHit> hits;
		hits.reserve(written - state.read);
		for (; state.read < written; ++state.read)
			hits.push_back(state.hits[state.read % HitCapacity]);
		return hits;
	}

	std::size_t WriteWatchpoints::Dropped() const
	{
		return state.dropped.load(std::memory_order_relaxed);
	}
}
