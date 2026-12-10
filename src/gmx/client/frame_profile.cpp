#include "gmx/client/frame_profile.h"

#include "gmx/log.h"
#include "gmx/platform/d3d9_device_patch.h"
#include "gmx/platform/process.h"

#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>

namespace gmx::client
{
	namespace
	{
		using Clock = std::chrono::steady_clock;
		constexpr auto Parts = static_cast<std::size_t>(ProfilePart::Count);
		constexpr std::array<const char*, Parts> Names = {"ground meshes made", "world meshes made", "meshes", "ground", "props", "prop quadtree", "props chosen",
			"prop models", "impostors", "impostors made", "decals and shadows", "lights", "detail sprites", "LOD node triangles", "tile triangles"};
		/// Frames between looks for a request
		constexpr int FramesPerCheck = 30;

		struct Totals
		{
			std::array<double, Parts> milliseconds{};
			std::array<long long, Parts> counts{};

			void Add(const Totals& other)
			{
				for (std::size_t p = 0; p < Parts; ++p)
				{
					milliseconds[p] += other.milliseconds[p];
					counts[p] += other.counts[p];
				}
			}
		};

		struct State
		{
			std::mutex mutex;
			std::atomic<bool> on = false;
			std::array<std::atomic<bool>, Parts> skipped{};
			Clock::time_point until;
			Clock::time_point since;
			Clock::time_point lastFrame;
			bool haveLast = false;
			/// This frame's, this second's and the slowest frame's this second
			Totals frame;
			Totals second;
			Totals worst;
			double frameSum = 0.0;
			double worstFrame = 0.0;
			long long frames = 0;
			int checks = 0;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		double Milliseconds(Clock::duration duration)
		{
			return std::chrono::duration<double, std::milli>(duration).count();
		}

		void Write(State& state)
		{
			double frames = static_cast<double>(state.frames);
			Log::Info("profile: {:.2f} ms a frame over {} frames, the slowest {:.2f} ms", state.frameSum / frames, state.frames, state.worstFrame);
			for (std::size_t p = 0; p < Parts; ++p)
			{
				Log::Info("profile:   {}: {:.2f} ms and {:.1f} a frame, in the slowest {:.2f} ms and {}", Names[p], state.second.milliseconds[p] / frames,
					static_cast<double>(state.second.counts[p]) / frames, state.worst.milliseconds[p], state.worst.counts[p]);
			}
		}
	}

	bool Profiling()
	{
		return Current().on.load(std::memory_order_relaxed);
	}

	bool ProfileSkips(ProfilePart part)
	{
		return Current().skipped[static_cast<std::size_t>(part)].load(std::memory_order_relaxed);
	}

	void ProfileAdd(ProfilePart part, double milliseconds, long long count)
	{
		if (!Profiling())
			return;
		auto& state = Current();
		std::scoped_lock lock(state.mutex);
		state.frame.milliseconds[static_cast<std::size_t>(part)] += milliseconds;
		state.frame.counts[static_cast<std::size_t>(part)] += count;
	}

	void ProfileFrame()
	{
		auto& state = Current();
		auto now = Clock::now();
		if (!state.on)
		{
			if (++state.checks % FramesPerCheck != 0)
				return;
			auto request = platform::ThisModulePath().replace_filename("gmx_profile.request");
			std::error_code error;
			if (!std::filesystem::exists(request, error))
				return;
			int seconds = 0;
			std::string words;
			{
				std::ifstream in(request);
				in >> seconds;
				for (std::string word; in >> word;)
				{
					words += " " + word;
					if (word == "nomeshes")
						state.skipped[static_cast<std::size_t>(ProfilePart::Meshes)] = true;
					else if (word == "noground")
						state.skipped[static_cast<std::size_t>(ProfilePart::Ground)] = true;
					else if (word == "noprops")
						state.skipped[static_cast<std::size_t>(ProfilePart::Props)] = true;
				}
			}
			std::filesystem::remove(request, error);
			if (seconds <= 0)
				seconds = 10;
			std::scoped_lock lock(state.mutex);
			state.frame = state.second = state.worst = {};
			state.frameSum = state.worstFrame = 0.0;
			state.frames = 0;
			state.haveLast = false;
			state.since = now;
			state.until = now + std::chrono::seconds(seconds);
			state.on = true;
			Log::Info("profile: started for {} s{}", seconds, words);
			platform::LogDeviceMemory();
			return;
		}
		std::scoped_lock lock(state.mutex);
		if (state.haveLast)
		{
			double frame = Milliseconds(now - state.lastFrame);
			state.frameSum += frame;
			++state.frames;
			state.second.Add(state.frame);
			if (frame > state.worstFrame)
			{
				state.worstFrame = frame;
				state.worst = state.frame;
			}
		}
		state.frame = {};
		state.lastFrame = now;
		state.haveLast = true;
		if (now - state.since >= std::chrono::seconds(1) && state.frames > 0)
		{
			Write(state);
			state.second = state.worst = {};
			state.frameSum = state.worstFrame = 0.0;
			state.frames = 0;
			state.since = now;
		}
		if (now >= state.until)
		{
			state.on = false;
			for (auto& skipped : state.skipped)
				skipped = false;
			Log::Info("profile: stopped");
		}
	}

	ProfileTimer::ProfileTimer(ProfilePart part, long long count)
		: count(count), part_(part), on_(Profiling()), started_(on_ ? Clock::now().time_since_epoch().count() : 0)
	{
	}

	ProfileTimer::~ProfileTimer()
	{
		if (on_)
			ProfileAdd(part_, Milliseconds(Clock::duration(Clock::now().time_since_epoch().count() - started_)), count);
	}
}
