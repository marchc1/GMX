#include "gmx/activation.h"

#include "gmx/fatal.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/platform/process.h"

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
			std::atomic<bool> available = true;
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
		if (on && !state.available)
		{
			Log::Warning("GMX stays off: its server half isn't all there");
			return;
		}

		// data before code when turning on, code before data when turning off
		if (on)
		{
			for (auto& changed : state.callbacks)
				changed(true);
		}
		if (auto switched = Detour::Switch(on); !switched)
		{
			auto why = std::format("turning GMX {}: {}", on ? "on" : "off", switched.error());
			if (platform::IsDedicatedServer())
				Fatal(why);
			Log::Error("{}", why);
			state.available = false;
		}
		if (!on)
		{
			for (auto& changed : state.callbacks)
				changed(false);
		}
		state.active = on;
		Log::Info("GMX is {}", on ? "on" : "off");
	}

	void SetServerHalfUnavailable(std::string_view why)
	{
		Current().available = false;
		Log::Error("GMX's own server stays stock: {}", why);
	}

	bool ServerHalfAvailable()
	{
		return Current().available;
	}

	void OnGmxSwitch(std::function<void(bool on)> changed)
	{
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		changed(state.active);
		state.callbacks.push_back(std::move(changed));
	}
}
