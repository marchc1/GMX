#include "gmx/hooking/detour.h"

#include <MinHook.h>

#include <format>
#include <mutex>
#include <utility>

namespace gmx
{
	namespace
	{
		std::expected<void, std::string> Check(MH_STATUS status, std::string_view action)
		{
			if (status == MH_OK)
				return {};
			return std::unexpected(std::format("{} failed: {}", action, MH_StatusToString(status)));
		}

		std::expected<void, std::string> InitializeOnce()
		{
			static std::once_flag once;
			static MH_STATUS status = MH_OK;
			std::call_once(once, [] { status = MH_Initialize(); });
			return Check(status, "MH_Initialize");
		}
	}

	Detour::Detour(void* target, void* original)
		: target_(target), original_(original)
	{
	}

	std::expected<Detour, std::string> Detour::Create(void* target, void* replacement)
	{
		if (auto initialized = InitializeOnce(); !initialized)
			return std::unexpected(initialized.error());

		void* original = nullptr;
		if (auto created = Check(MH_CreateHook(target, replacement, &original), "MH_CreateHook"); !created)
			return std::unexpected(created.error());

		return Detour(target, original);
	}

	Detour::~Detour()
	{
		if (target_)
			MH_RemoveHook(target_);
	}

	Detour::Detour(Detour&& other) noexcept
		: target_(std::exchange(other.target_, nullptr)), original_(std::exchange(other.original_, nullptr))
	{
	}

	Detour& Detour::operator=(Detour&& other) noexcept
	{
		if (this != &other)
		{
			if (target_)
				MH_RemoveHook(target_);
			target_ = std::exchange(other.target_, nullptr);
			original_ = std::exchange(other.original_, nullptr);
		}
		return *this;
	}

	std::expected<void, std::string> Detour::Enable()
	{
		return Check(MH_EnableHook(target_), "MH_EnableHook");
	}

	std::expected<void, std::string> Detour::Disable()
	{
		return Check(MH_DisableHook(target_), "MH_DisableHook");
	}
}
