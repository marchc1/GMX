#include "gmx/activation.h"

#include "gmx/fatal.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"

#include <atomic>
#include <format>
#include <mutex>
#include <vector>

namespace gmx
{
	namespace
	{
		struct State
		{
			std::atomic<bool> active = true;
			std::mutex mutex;
			std::vector<std::function<void(bool)>> callbacks;
		};

		State& Current()
		{
			static State state;
			return state;
		}
	}

	bool GmxActive()
	{
		return Current().active;
	}

	void StartSwitch(bool on)
	{
		Current().active = on;
		Detour::FollowSwitch(on);
	}

	void SetGmxActive(bool on)
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		if (state.active == on)
			return;

		// data before code when turning on, code before data when turning off
		if (on)
		{
			for (auto& changed : state.callbacks)
				changed(true);
		}
		if (auto switched = Detour::Switch(on); !switched)
			Fatal(std::format("turning GMX {}: {}", on ? "on" : "off", switched.error()));
		if (!on)
		{
			for (auto& changed : state.callbacks)
				changed(false);
		}
		state.active = on;
		Log::Info("GMX is {}", on ? "on" : "off");
	}

	void OnGmxSwitch(std::function<void(bool on)> changed)
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		changed(state.active);
		state.callbacks.push_back(std::move(changed));
	}
}
