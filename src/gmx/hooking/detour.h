#pragma once

#include <expected>
#include <string>

namespace gmx
{
	/// Redirects a function to a replacement. Removed again when destroyed.
	/// Once detours follow GMX's switch (the dedicated server, activation.h), an enabled one is only hooked while
	/// GMX is on
	class Detour
	{
	public:
		static std::expected<Detour, std::string> Create(void* target, void* replacement);

		~Detour();
		Detour(Detour&& other) noexcept;
		Detour& operator=(Detour&& other) noexcept;
		Detour(const Detour&) = delete;
		Detour& operator=(const Detour&) = delete;

		std::expected<void, std::string> Enable();
		/// Hooked whether GMX is on or not
		std::expected<void, std::string> EnableAlways();
		std::expected<void, std::string> Disable();

		/// Calls through to the function as it was before the detour
		template <class Function>
		Function Original() const
		{
			return reinterpret_cast<Function>(original_);
		}

		/// From now on enabled detours follow the switch, starting at on. Before any are enabled
		static void FollowSwitch(bool on);
		/// Hooks or unhooks every detour that follows the switch, in one go
		static std::expected<void, std::string> Switch(bool on);

	private:
		Detour(void* target, void* original);

		void* target_ = nullptr;
		void* original_ = nullptr;
	};
}
