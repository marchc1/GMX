#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <vector>

// Hardware write watchpoints. The CPU traps right after an instruction writes a watched address,
// with the writer still on the stack

namespace gmx::platform
{
	struct WatchHit
	{
		int slot = 0;
		/// The address after the writing instruction, then return addresses
		std::array<std::uintptr_t, 6> frames{};
		std::size_t depth = 0;
	};

	/// The debug registers of the thread that installed it. Only that thread's writes trap
	/// <b>NOTE:</b> One per process
	class WriteWatchpoints
	{
	public:
		static constexpr int Slots = 4;

		static std::expected<WriteWatchpoints, std::string> Install();

		~WriteWatchpoints();
		WriteWatchpoints(WriteWatchpoints&& other) noexcept;
		WriteWatchpoints& operator=(WriteWatchpoints&&) = delete;
		WriteWatchpoints(const WriteWatchpoints&) = delete;
		WriteWatchpoints& operator=(const WriteWatchpoints&) = delete;

		/// length is 1, 2, 4 or 8 and address is aligned to it
		std::expected<void, std::string> Watch(int slot, const void* address, std::size_t length);
		std::expected<void, std::string> Clear(int slot);

		/// Hits since the last call, oldest first
		std::vector<WatchHit> TakeHits();

		/// Hits that didn't fit between two TakeHits calls
		std::size_t Dropped() const;

	private:
		WriteWatchpoints() = default;

		bool owner_ = false;
	};
}
