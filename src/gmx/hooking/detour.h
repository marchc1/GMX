#pragma once

#include <expected>
#include <string>

namespace gmx
{
	/// Redirects a function to a replacement. Removed again when destroyed.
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
		std::expected<void, std::string> Disable();

		/// Calls through to the function as it was before the detour
		template <class Function>
		Function Original() const
		{
			return reinterpret_cast<Function>(original_);
		}

	private:
		Detour(void* target, void* original);

		void* target_ = nullptr;
		void* original_ = nullptr;
	};
}
