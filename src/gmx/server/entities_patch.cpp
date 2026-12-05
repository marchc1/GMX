#include "gmx/server/entities_patch.h"

#include "gmx/engine/chunk_streaming.h"
#include "gmx/engine/origin_encoding_patch.h"

#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/math/matrix.h"
#include "gmx/math/transform.h"
#include "gmx/mirror/divergence_monitor.h"
#include "gmx/mirror/divergence_report.h"
#include "gmx/platform/process.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/datadesc.h"
#include "gmx/server/entities.h"
#include "gmx/server/entity_frame.h"
#include "gmx/server/collider_chunks.h"
#include "gmx/server/server_binary.h"
#include "gmx/mirror/mirror.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/creation_patch.h"
#include "gmx/vphysics/bsp_insert_physics.h"
#include "gmx/vphysics/level_physics.h"
#include "gmx/vphysics/position_patch.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <charconv>
#include <cstring>
#include <cmath>
#include <chrono>
#include <limits>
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
		using CalcAbsolutePositionFn = void (*)(std::byte* entity);
		using ParentToWorldFn = const math::Matrix3x4f* (*)(std::byte* entity, math::Matrix3x4f* scratch);
		using AngleMatrixFn = void (*)(const float* angles, const math::Vector3f* position, math::Matrix3x4f* matrix);
		using ConcatTransformsFn = void (*)(const math::Matrix3x4f* a, const math::Matrix3x4f* b, math::Matrix3x4f* out);

		using Clock = std::chrono::steady_clock;
		constexpr auto ReportInterval = std::chrono::seconds(30);

		/// MAX_PLAYERS
		constexpr int MaxPlayers = 128;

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
			CalcAbsolutePositionFn originalCalcAbsolutePosition = nullptr;
			std::vector<Detour> detours;

			Clock::time_point nextReport{};
			std::size_t reportedDivergences = 0;
			/// m_iClassname, a string_t
			std::ptrdiff_t classname = 0;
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

		/// Where a child's float origin is about to be worked out from its parent's float matrix, the same float, and
		/// the double from its parent's double. An attachment's matrix comes from the parent's bones, so for that the
		/// parent is put in an entity frame around its double first
		std::optional<std::pair<math::Vector3f, math::Vector3d>> ChildOrigin(std::byte* entity)
		{
			auto& state = Current();
			auto& entities = *state.entities;
			const auto& binary = state.binary;
			auto* parent = entities.FromHandle(*reinterpret_cast<const std::uint32_t*>(entity + binary.moveParentOffset));
			if (!parent || !entities.Origins().Tracks(entities.AbsOrigin(parent)))
				return std::nullopt;

			auto parentToWorld = reinterpret_cast<ParentToWorldFn>(binary.parentToWorldTransform);
			const auto* local = reinterpret_cast<const math::Vector3f*>(entity + binary.localOriginOffset);
			math::Matrix3x4f scratch;

			math::Matrix3x4d parentDouble;
			if (*reinterpret_cast<const std::uint8_t*>(entity + binary.parentAttachmentOffset) == 0)
				parentDouble = entities.ToWorld(parent);
			else
			{
				// first: leaving the frame sets the bones up again, which the game's own pass then reads
				auto origin = entities.Origin(parent);
				EntityFrame frame(entities, origin);
				if (!frame.Place(parent))
					return std::nullopt;
				parentDouble = math::Matrix3x4d::FromFloat(*parentToWorld(entity, &scratch));
				parentDouble.SetOrigin(parentDouble.Origin() + origin);
			}
			auto value = math::VectorTransform(math::Vector3d(*local), parentDouble);

			math::Matrix3x4f localMatrix;
			math::Matrix3x4f world;
			reinterpret_cast<AngleMatrixFn>(binary.angleMatrix)(reinterpret_cast<const float*>(entity + binary.localAnglesOffset), local,
				&localMatrix);
			reinterpret_cast<ConcatTransformsFn>(binary.concatTransforms)(parentToWorld(entity, &scratch), &localMatrix, &world);
			math::Vector3f written{world.m[0][3], world.m[1][3], world.m[2][3]};
			if (!SameWithinFloat(written, value))
				return std::nullopt;
			return std::pair{written, value};
		}

		/// A child's origin is worked out from its parent's float matrix, which far out is a coarse step off its double
		void CalcAbsolutePositionHook(std::byte* entity)
		{
			auto& state = Current();
			auto& entities = *state.entities;
			// in an entity frame the floats are relative to it, and it takes care of them
			auto* frame = EntityFrame::Active();
			bool framed = frame && !frame->Suspended();
			if (!framed && entities.AbsTransformDirty(entity) && entities.HasParent(entity) &&
				entities.Origins().Tracks(entities.AbsOrigin(entity)))
			{
				if (auto child = ChildOrigin(entity))
					entities.ExpectOrigin(entity, child->first, child->second);
			}
			state.originalCalcAbsolutePosition(entity);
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

		/// CBaseEntity::VPhysicsGetObjectList: a ragdoll's bones in its m_ragPos order
		constexpr int ObjectListSlot = 169;
		constexpr int MaxRagdollBones = 32;
		constexpr std::string_view RagdollBones = "m_ragPos[";

		/// The double on the axes where the float is a coarse step of it, the float where it's finer than the difference
		std::optional<math::Vector3d> Merged(const math::Vector3d& value, const math::Vector3f& floats)
		{
			const float axes[3] = {floats.x, floats.y, floats.z};
			math::Vector3d merged;
			for (int axis = 0; axis < 3; ++axis)
			{
				double step = std::nextafter(axes[axis], std::numeric_limits<float>::infinity()) - axes[axis];
				bool coarse = std::abs(value[axis] - axes[axis]) <= 2.0 * step;
				merged[axis] = coarse ? value[axis] : axes[axis];
			}
			return merged;
		}

		/// The double of an entity's physics object, while the floats are what vphysics gave for it. A ragdoll's other
		/// bones are worked out from their parent's float matrix: they get the double where the float is too coarse
		/// to tell them from it
		std::optional<math::Vector3d> PhysicsDouble(std::byte* entity, int index, const math::Vector3f& floats, bool derived = false)
		{
			auto objects = vphysics::DoublePhysicsObjects();
			if (index < 0 || index >= MaxRagdollBones || !objects)
				return std::nullopt;
			using ObjectListFn = int (*)(void* entity, void** list, int max);
			void* list[MaxRagdollBones] = {};
			int count = (*reinterpret_cast<ObjectListFn**>(entity))[ObjectListSlot](entity, list, MaxRagdollBones);
			if (index >= count || !list[index])
				return std::nullopt;
			auto value = objects->GetPosition(static_cast<vphysics::GamePhysicsObject*>(list[index])).position;
			if (derived)
				return Merged(value, floats);
			if (!mirror::SameBits(mirror::Narrow(value), floats))
				return std::nullopt;
			return value;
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
			std::optional<math::Vector3d> tracked;
			if (entities.Origins().Tracks(entities.AbsOrigin(entity)) && mirror::SameBits(*entities.AbsOrigin(entity), floats))
				tracked = entities.Origin(entity);
			// a double that's only the float is one game code wrote: a moving ragdoll sets its origin to its first
			// bone's float, and its physics object has the double
			if (tracked && *tracked != math::Vector3d(floats))
				sent.value = *tracked;
			else if (auto physics = PhysicsDouble(entity, 0, floats))
				sent.value = *physics;
			else if (tracked)
				sent.value = *tracked;
			return sent;
		}

		/// A ragdoll bone's double
		std::optional<math::Vector3d> NetworkedField(const std::byte* object, std::string_view prop, const math::Vector3f& floats)
		{
			if (!prop.starts_with(RagdollBones))
				return std::nullopt;
			auto digits = prop.substr(RagdollBones.size());
			while (!digits.empty() && digits.front() == ' ')
				digits.remove_prefix(1);
			int index = -1;
			std::from_chars(digits.data(), digits.data() + digits.size(), index);
			return PhysicsDouble(const_cast<std::byte*>(object), index, floats, true);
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

		/// Every player, bots too, is what chunks load around. Players are the edicts after the world
		void SetViewers(State& state)
		{
			if (!state.classname || !state.entities)
				return;
			for (int index = 1; index <= MaxPlayers; ++index)
			{
				auto* entity = state.entities->FromIndex(index);
				if (!entity)
					continue;
				const char* classname;
				std::memcpy(&classname, entity + state.classname, sizeof(classname));
				if (classname && std::strcmp(classname, "player") == 0)
					engine::SetViewer(entity, state.entities->Origin(entity));
			}
		}

		void GameFrameHook(void* gameDll, bool simulating)
		{
			auto& state = Current();
			state.originalGameFrame(gameDll, simulating);
			SetViewers(state);
			UpdateColliderChunks();
			engine::UpdateChunks();
			vphysics::UpdateBspInsertPhysics();
			vphysics::UpdateLevelPhysics();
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
		if (auto classname = FindDataDescOffset(image, "m_iClassname", FieldType::String))
			state.classname = *classname;
		else
			Log::Warning("entities: no m_iClassname, chunks don't load around players: {}", classname.error());

		for (auto hooked : {
				 Hook(state, binary->onAddEntity, &OnAddEntityHook, state.originalOnAdd),
				 Hook(state, binary->onRemoveEntity, &OnRemoveEntityHook, state.originalOnRemove),
				 Hook(state, binary->gameFrame, &GameFrameHook, state.originalGameFrame),
				 Hook(state, binary->vphysicsUpdate, &VPhysicsUpdateHook, state.originalVPhysicsUpdate),
				 Hook(state, binary->calcAbsolutePosition, &CalcAbsolutePositionHook, state.originalCalcAbsolutePosition),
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
