#include "gmx/server/origin_mirror_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/mirror/divergence_monitor.h"
#include "gmx/mirror/divergence_report.h"
#include "gmx/mirror/shadow_table.h"
#include "gmx/platform/process.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/server_binary.h"

#include <chrono>
#include <optional>
#include <vector>

namespace gmx::server
{
	namespace
	{
		using EntityListFn = void (*)(void* list, void* handleEntity, const void* handle);
		using GameFrameFn = void (*)(void* gameDll, bool simulating);
		using GetBaseEntityFn = std::byte* (*)(void* handleEntity);

		using Clock = std::chrono::steady_clock;
		constexpr auto ReportInterval = std::chrono::seconds(30);

		constexpr mirror::Field AbsOrigin{"m_vecAbsOrigin"};

		struct State
		{
			ServerBinary binary;
			mirror::ShadowTable table;
			// made on the first frame, so the watchpoints belong to the game thread
			std::optional<mirror::DivergenceMonitor> monitor;

			EntityListFn originalOnAdd = nullptr;
			EntityListFn originalOnRemove = nullptr;
			GameFrameFn originalGameFrame = nullptr;
			std::vector<Detour> detours;

			Clock::time_point nextReport{};
			std::size_t reportedDivergences = 0;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		std::byte* BaseEntityOf(const State& state, void* handleEntity)
		{
			auto vtable = *static_cast<const std::byte* const*>(handleEntity);
			auto getBaseEntity = *reinterpret_cast<const GetBaseEntityFn*>(vtable + state.binary.getBaseEntitySlot);
			return getBaseEntity(handleEntity);
		}

		math::Vector3f* AbsOriginOf(const State& state, std::byte* entity)
		{
			return reinterpret_cast<math::Vector3f*>(entity + state.binary.absOriginOffset);
		}

		void OnAddEntityHook(void* list, void* handleEntity, const void* handle)
		{
			auto& state = Current();
			state.originalOnAdd(list, handleEntity, handle);

			if (auto entity = BaseEntityOf(state, handleEntity))
				state.table.Track(AbsOriginOf(state, entity), AbsOrigin, entity);
		}

		void OnRemoveEntityHook(void* list, void* handleEntity, const void* handle)
		{
			auto& state = Current();
			if (auto entity = BaseEntityOf(state, handleEntity))
			{
				if (state.monitor)
					state.monitor->ForgetOwner(entity);
				else
					state.table.ForgetOwner(entity);
			}

			state.originalOnRemove(list, handleEntity, handle);
		}

		void StartMonitor(State& state)
		{
			auto watchpoints = platform::WriteWatchpoints::Install();
			if (!watchpoints)
				Log::Warning("mirror: counting only, no write sampling: {}", watchpoints.error());

			auto own = platform::ModuleContaining(reinterpret_cast<const void*>(&StartMonitor));

			mirror::DivergenceMonitor::Options options{
				.classOf = &platform::ClassNameOf,
				.ignoredCode = own ? own->code : std::span<const std::byte>{},
				.onNewWriter = [](const mirror::WriterSite& site) { Log::Info("mirror: new writer {}", mirror::DescribeWriter(site)); },
			};

			std::optional<platform::WriteWatchpoints> sampling;
			if (watchpoints)
				sampling.emplace(std::move(*watchpoints));
			state.monitor.emplace(state.table, std::move(sampling), std::move(options));
			state.nextReport = Clock::now() + ReportInterval;

			Log::Info("mirror: watching m_vecAbsOrigin of {} entities, {}", state.table.Size(),
				state.monitor->Sampling() ? "sampling writers" : "counting only");
		}

		void ReportIfDue(State& state)
		{
			auto now = Clock::now();
			if (now < state.nextReport)
				return;
			state.nextReport = now + ReportInterval;

			const auto& monitor = *state.monitor;
			if (monitor.Divergences().Total() == state.reportedDivergences)
				return;
			state.reportedDivergences = monitor.Divergences().Total();

			Log::Info("mirror: {} shadows, {} divergences, {} writes caught at {} sites", state.table.Size(),
				monitor.Divergences().Total(), monitor.Writers().Total(), monitor.Writers().Distinct());
			for (const auto& line : mirror::DescribeDivergences(monitor, 10))
				Log::Info("mirror:   {}", line);
			for (const auto& line : mirror::DescribeWriters(monitor, 20))
				Log::Info("mirror:   {}", line);
		}

		void GameFrameHook(void* gameDll, bool simulating)
		{
			auto& state = Current();
			state.originalGameFrame(gameDll, simulating);

			if (!state.monitor)
				StartMonitor(state);
			state.monitor->EndFrame();
			ReportIfDue(state);
		}

		template <class Fn>
		std::expected<void, std::string> Hook(State& state, std::uintptr_t target, Fn hook, Fn& original)
		{
			auto detour = Detour::Create(reinterpret_cast<void*>(target), reinterpret_cast<void*>(hook));
			if (!detour)
				return std::unexpected(detour.error());

			original = detour->Original<Fn>();
			state.detours.push_back(std::move(*detour));
			return {};
		}
	}

	std::expected<void, std::string> OriginMirrorPatch::Apply(const ModuleImage& image)
	{
		auto binary = ServerBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());

		if (!platform::HasLaunchOption(TraceWritesOption))
			return {};

		auto& state = Current();
		state.binary = *binary;

		for (auto hooked : {
				 Hook(state, binary->onAddEntity, &OnAddEntityHook, state.originalOnAdd),
				 Hook(state, binary->onRemoveEntity, &OnRemoveEntityHook, state.originalOnRemove),
				 Hook(state, binary->gameFrame, &GameFrameHook, state.originalGameFrame),
			 })
		{
			if (!hooked)
			{
				state.detours.clear();
				return hooked;
			}
		}

		for (auto& detour : state.detours)
		{
			if (auto enabled = detour.Enable(); !enabled)
			{
				state.detours.clear();
				return enabled;
			}
		}

		Log::Info("mirror: {} given, tracing writes to m_vecAbsOrigin (+{:#x})", TraceWritesOption, binary->absOriginOffset);
		return {};
	}
}
