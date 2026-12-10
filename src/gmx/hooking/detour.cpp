#include "gmx/hooking/detour.h"

#include <MinHook.h>

#include <format>
#include <mutex>
#include <unordered_set>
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

		struct Switched
		{
			std::mutex mutex;
			bool following = false;
			bool on = true;
			/// Targets of the enabled detours that follow the switch
			std::unordered_set<void*> targets;
		};

		Switched& State()
		{
			static Switched switched;
			return switched;
		}

		/// The SwitchRole the thread is under
		constexpr int RoleNone = 0;
		constexpr int RoleFollows = 1;
		constexpr int RoleStaysOn = 2;
		thread_local int threadRole = RoleNone;

		void Forget(void* target)
		{
			auto& switched = State();
			std::scoped_lock lock(switched.mutex);
			switched.targets.erase(target);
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
		if (!target_)
			return;
		Forget(target_);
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
			{
				Forget(target_);
				MH_RemoveHook(target_);
			}
			target_ = std::exchange(other.target_, nullptr);
			original_ = std::exchange(other.original_, nullptr);
		}
		return *this;
	}

	Detour::SwitchRole::SwitchRole(bool followsSwitch)
		: outer_(std::exchange(threadRole, followsSwitch ? RoleFollows : RoleStaysOn))
	{
	}

	Detour::SwitchRole::~SwitchRole()
	{
		threadRole = outer_;
	}

	std::expected<void, std::string> Detour::Enable()
	{
		auto& switched = State();
		std::scoped_lock lock(switched.mutex);
		if (switched.following && threadRole != RoleStaysOn)
		{
			switched.targets.insert(target_);
			if (!switched.on)
				return {};
		}
		return Check(MH_EnableHook(target_), "MH_EnableHook");
	}

	std::expected<void, std::string> Detour::EnableAlways()
	{
		return Check(MH_EnableHook(target_), "MH_EnableHook");
	}

	std::expected<void, std::string> Detour::Disable()
	{
		Forget(target_);
		auto status = MH_DisableHook(target_);
		return Check(status == MH_ERROR_DISABLED ? MH_OK : status, "MH_DisableHook");
	}

	void Detour::FollowSwitch(bool on)
	{
		auto& switched = State();
		std::scoped_lock lock(switched.mutex);
		switched.following = true;
		switched.on = on;
	}

	std::expected<void, std::string> Detour::Switch(bool on)
	{
		auto& switched = State();
		std::scoped_lock lock(switched.mutex);
		if (!switched.following || switched.on == on)
			return {};
		switched.on = on;
		for (auto* target : switched.targets)
		{
			auto queued = on ? MH_QueueEnableHook(target) : MH_QueueDisableHook(target);
			if (auto checked = Check(queued, on ? "MH_QueueEnableHook" : "MH_QueueDisableHook"); !checked)
				return checked;
		}
		return Check(MH_ApplyQueued(), "MH_ApplyQueued");
	}
}
