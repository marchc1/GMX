#include "gmx/server/entities_patch.h"

#include "gmx/engine/origin_encoding_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/mirror/divergence_monitor.h"
#include "gmx/mirror/divergence_report.h"
#include "gmx/platform/process.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/entities.h"
#include "gmx/server/entity_frame.h"
#include "gmx/server/server_binary.h"
#include "gmx/mirror/mirror.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/creation_patch.h"
#include "gmx/vphysics/position_patch.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <charconv>
#include <chrono>
#include <optional>
#include <string_view>
#include <vector>

namespace gmx::server
{
	namespace
	{
		using EntityListFn = void (*)(void* list, void* handleEntity, const void* handle);
		using GameFrameFn = void (*)(void* gameDll, bool simulating);
		using VPhysicsUpdateFn = void (*)(std::byte* entity, void* physics);
		using GetBaseEntityFn = std::byte* (*)(void* handleEntity);

		using Clock = std::chrono::steady_clock;
		constexpr auto ReportInterval = std::chrono::seconds(30);

		struct State
		{
			ServerBinary binary;
			std::optional<Entities> entities;
			bool tracing = false;
			// made on the first frame, so the watchpoints belong to the game thread
			std::optional<mirror::DivergenceMonitor> monitor;

			EntityListFn originalOnAdd = nullptr;
			EntityListFn originalOnRemove = nullptr;
			GameFrameFn originalGameFrame = nullptr;
			VPhysicsUpdateFn originalVPhysicsUpdate = nullptr;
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

		std::uint32_t HandleValue(const void* handle)
		{
			return *static_cast<const std::uint32_t*>(handle);
		}

		void OnAddEntityHook(void* list, void* handleEntity, const void* handle)
		{
			auto& state = Current();
			state.originalOnAdd(list, handleEntity, handle);

			if (auto entity = BaseEntityOf(state, handleEntity))
			{
				state.entities->Added(entity, HandleValue(handle));
				if (auto* frame = EntityFrame::Active())
					frame->Created(entity);
			}
		}

		void OnRemoveEntityHook(void* list, void* handleEntity, const void* handle)
		{
			auto& state = Current();
			if (auto entity = BaseEntityOf(state, handleEntity))
			{
				if (state.monitor)
					state.monitor->ForgetOwner(entity);
				if (auto* frame = EntityFrame::Active())
					frame->Removed(entity);
				state.entities->Removed(entity, HandleValue(handle));
			}

			state.originalOnRemove(list, handleEntity, handle);
		}

		/// Physics is moving the entity, through float. Its double comes from the physics object
		void VPhysicsUpdateHook(std::byte* entity, void* physics)
		{
			auto& state = Current();
			auto objects = vphysics::DoublePhysicsObjects();
			// shadows follow their entity; for them the entity's origin is the source
			if (!objects || !physics || !state.entities->Origins().Tracks(state.entities->AbsOrigin(entity)) ||
				!state.entities->MovedByPhysics(entity))
				return state.originalVPhysicsUpdate(entity, physics);

			// the game updates the partition and touches as soon as it sets the float, and those want the double
			auto object = static_cast<vphysics::GamePhysicsObject*>(physics);
			auto pose = objects->GetPosition(object);
			auto written = objects->GameGetPosition(object);
			if (SameWithinFloat(written, pose.position))
				state.entities->ExpectOrigin(entity, written, pose.position);

			state.originalVPhysicsUpdate(entity, physics);

			// parented and unreasonable positions don't take the physics position
			if (SameWithinFloat(*state.entities->AbsOrigin(entity), pose.position))
				state.entities->AcceptOrigin(entity, pose.position);
		}

		/// A physics object is being made for an entity, at its float origin through float metres. Most code sets
		/// the position before Spawn, so the entity's double can be much finer than that
		void ObjectCreated(vphysics::GamePhysicsObject* object, void* gameData)
		{
			auto& state = Current();
			auto objects = vphysics::DoublePhysicsObjects();
			auto entity = static_cast<std::byte*>(gameData);
			if (!objects || !entity || !state.entities->Origins().Tracks(state.entities->AbsOrigin(entity)))
				return;

			// made in an entity frame: relative to it until it ends
			if (auto* entityFrame = EntityFrame::Active(); entityFrame && !entityFrame->Suspended() && engine::FrameOrigin())
			{
				entityFrame->CreatedObject(object);
				return;
			}
			// made in another frame, from positions relative to it
			if (auto frame = engine::FrameOrigin())
			{
				auto pose = objects->GetPosition(object);
				objects->SetPosition(object, *frame + pose.position, pose.angles, true);
				return;
			}

			auto floatOrigin = *state.entities->AbsOrigin(entity);
			// far out the game's float 0.0254 alone is inches off
			auto origin = state.entities->Origin(entity);
			if (origin == math::Vector3d(floatOrigin) && !vphysics::IsFar(origin))
				return;

			// ragdoll bones and the like aren't made at the entity origin
			auto pose = objects->GetPosition(object);
			if (SameWithinFloat(floatOrigin, pose.position))
				objects->SetPosition(object, origin, pose.angles, true);
		}

		/// A float position vphysics was given for an entity's object: its origin, or another the entity keeps
		std::optional<math::Vector3d> GameDataOrigin(void* gameData, const math::Vector3f& position)
		{
			auto& entities = *Current().entities;
			auto entity = static_cast<std::byte*>(gameData);
			if (!entities.Origins().Tracks(entities.AbsOrigin(entity)))
				return std::nullopt;
			// often the same float as the origin, and not the same double
			if (auto standIn = entities.TakeStandIn(entity, position))
				return standIn;
			if (mirror::SameBits(*entities.AbsOrigin(entity), position))
				return entities.Origin(entity);
			return std::nullopt;
		}

		/// What a wide m_vecOrigin sends for an entity: its double, where the floats are its unparented origin
		std::optional<engine::SentOrigin> NetworkedOrigin(int index, const math::Vector3f& floats)
		{
			engine::SentOrigin sent{.value = math::Vector3d(floats)};
			auto& state = Current();
			if (!state.entities)
				return std::nullopt;
			auto& entities = *state.entities;
			auto* entity = entities.FromIndex(index);
			if (!entity)
				return std::nullopt;
			if (entities.HasParent(entity))
			{
				sent.world = false;
				return sent;
			}
			if (entities.Origins().Tracks(entities.AbsOrigin(entity)) && mirror::SameBits(*entities.AbsOrigin(entity), floats))
				sent.value = entities.Origin(entity);
			return sent;
		}

		/// CBaseEntity::VPhysicsGetObjectList: a ragdoll's bones in its m_ragPos order
		constexpr int ObjectListSlot = 169;
		constexpr int MaxRagdollBones = 32;
		constexpr std::string_view RagdollBones = "m_ragPos[";

		/// A ragdoll bone's double, while its floats are still what vphysics gave
		std::optional<math::Vector3d> NetworkedField(const std::byte* object, std::string_view prop, const math::Vector3f& floats)
		{
			if (!prop.starts_with(RagdollBones))
				return std::nullopt;
			auto digits = prop.substr(RagdollBones.size());
			while (!digits.empty() && digits.front() == ' ')
				digits.remove_prefix(1);
			int index = -1;
			std::from_chars(digits.data(), digits.data() + digits.size(), index);
			auto objects = vphysics::DoublePhysicsObjects();
			if (index < 0 || index >= MaxRagdollBones || !objects)
				return std::nullopt;

			using ObjectListFn = int (*)(void* entity, void** list, int max);
			auto* entity = const_cast<std::byte*>(object);
			void* list[MaxRagdollBones] = {};
			int count = (*reinterpret_cast<ObjectListFn**>(entity))[ObjectListSlot](entity, list, MaxRagdollBones);
			if (index >= count || !list[index])
				return std::nullopt;
			auto value = objects->GetPosition(static_cast<vphysics::GamePhysicsObject*>(list[index])).position;
			if (!mirror::SameBits(mirror::Narrow(value), floats))
				return std::nullopt;
			return value;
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
			state.monitor.emplace(state.entities->Origins(), std::move(sampling), std::move(options));
			state.nextReport = Clock::now() + ReportInterval;

			Log::Info("mirror: watching m_vecAbsOrigin of {} entities, {}", state.entities->Origins().Size(),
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

			Log::Info("mirror: {} shadows, {} divergences, {} writes caught at {} sites", state.entities->Origins().Size(),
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
			if (!state.tracing)
				return;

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

	Entities* TrackedEntities()
	{
		auto& entities = Current().entities;
		return entities ? &*entities : nullptr;
	}

	std::expected<void, std::string> EntitiesPatch::Apply(const ModuleImage& image)
	{
		auto binary = ServerBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());

		auto& state = Current();
		state.binary = *binary;
		state.entities.emplace(*binary);
		state.tracing = platform::HasLaunchOption(TraceWritesOption);

		for (auto hooked : {
				 Hook(state, binary->onAddEntity, &OnAddEntityHook, state.originalOnAdd),
				 Hook(state, binary->onRemoveEntity, &OnRemoveEntityHook, state.originalOnRemove),
				 Hook(state, binary->gameFrame, &GameFrameHook, state.originalGameFrame),
				 Hook(state, binary->vphysicsUpdate, &VPhysicsUpdateHook, state.originalVPhysicsUpdate),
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

		vphysics::SetObjectCreatedHandler(&ObjectCreated);
		ConnectEntityFrames();
		vphysics::SetGameDataPosition(&GameDataOrigin);
		engine::SetOriginProvider(&NetworkedOrigin);
		engine::SetFieldProvider(&NetworkedField);

		if (state.tracing)
			Log::Info("mirror: {} given, tracing writes to m_vecAbsOrigin (+{:#x})", TraceWritesOption, binary->absOriginOffset);
		return {};
	}
}
