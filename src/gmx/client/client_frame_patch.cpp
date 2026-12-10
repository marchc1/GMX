#include "gmx/client/client_frame_patch.h"

#include "gmx/client/client_binary.h"
#include "gmx/client/client_frame_sites.h"
#include "gmx/client/detail_objects.h"
#include "gmx/client/level_renderer.h"
#include "gmx/client/model_lighting_patch.h"
#include "gmx/client/sea_water.h"
#include "gmx/vphysics/level_physics.h"
#include "gmx/engine/double_queries.h"
#include "gmx/engine/handshake_patch.h"
#include "gmx/engine/map_bounds.h"
#include "gmx/engine/map_files_patch.h"
#include "gmx/level/level.h"
#include "gmx/engine/origin_encoding_patch.h"
#include "gmx/hooking/detour.h"
#include "gmx/log.h"
#include "gmx/memory/code.h"
#include "gmx/mirror/mirror.h"
#include "gmx/platform/rtti.h"
#include "gmx/server/coord_limit_patch.h"

#include <cmath>
#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gmx::client
{
	namespace
	{
		// ClientFrameStage_t
		constexpr int FrameStart = 0;
		constexpr int RenderEnd = 6;

		/// The checks for a reasonable position (Lua's SetPos, removing "crazy" physics) take the server's limit, from the
		/// frame. Lua can put a client entity anywhere in the world
		constexpr float FrameCoordinateLimit = server::MaxEntityPosCoord;

		/// How far into an entity to look for its origin's history
		constexpr std::ptrdiff_t HistorySearch = 0x2000;

		// Where in C_RopeKeyframe to look for its rope physics, and ROPE_MAX_SEGMENTS
		constexpr std::ptrdiff_t RopeSearchFrom = 0x900;
		constexpr std::ptrdiff_t RopeSearchTo = 0x3000;
		constexpr int RopeMaxNodes = 64;

		// fieldtype_t's FIELD_VECTOR and FIELD_POSITION_VECTOR
		constexpr int FieldVector = 3;
		constexpr int FieldPositionVector = 15;

		/// The game's numbers the frame's shifts use (client_frame_sites.h), for this build
		struct Layout
		{
			std::ptrdiff_t historyValue = 0;
			std::ptrdiff_t historyEntries = 0;
			std::ptrdiff_t historyCapacity = 0;
			std::ptrdiff_t historyFirst = 0;
			std::ptrdiff_t historyCount = 0;
			std::ptrdiff_t historyLastNetworked = 0;
			std::size_t historyEntrySize = 0;
			std::ptrdiff_t historyEntryValue = 0;
			std::ptrdiff_t ropeNodeCount = 0;
			std::ptrdiff_t ropeSprings = 0;
			std::size_t ropeNodeSize = 0;
			std::ptrdiff_t mapFields = 0;
			std::ptrdiff_t mapFieldCount = 0;
			std::ptrdiff_t mapBase = 0;
			std::size_t fieldSize = 0;
			std::ptrdiff_t fieldType = 0;
			std::ptrdiff_t fieldName = 0;
			std::ptrdiff_t fieldPackedOffset = 0;
		};

		std::expected<Layout, std::string> ResolveLayout()
		{
			Layout layout;
			std::string missing;
			auto take = [&missing](const auto& value, auto& into) {
				if (auto got = value.Get())
					into = *got;
				else if (missing.empty())
					missing = got.error();
			};
			take(sites::HistoryValue, layout.historyValue);
			take(sites::HistoryEntries, layout.historyEntries);
			take(sites::HistoryCapacity, layout.historyCapacity);
			take(sites::HistoryFirst, layout.historyFirst);
			take(sites::HistoryCount, layout.historyCount);
			take(sites::HistoryLastNetworked, layout.historyLastNetworked);
			take(sites::HistoryEntrySize, layout.historyEntrySize);
			take(sites::HistoryEntryValue, layout.historyEntryValue);
			take(sites::RopeNodeCount, layout.ropeNodeCount);
			take(sites::RopeSprings, layout.ropeSprings);
			take(sites::RopeNodeSize, layout.ropeNodeSize);
			take(sites::DataMapFields, layout.mapFields);
			take(sites::DataMapFieldCount, layout.mapFieldCount);
			take(sites::DataMapBase, layout.mapBase);
			take(sites::TypeDescriptionSize, layout.fieldSize);
			take(sites::TypeDescriptionType, layout.fieldType);
			take(sites::TypeDescriptionName, layout.fieldName);
			take(sites::TypeDescriptionPackedOffset, layout.fieldPackedOffset);
			if (!missing.empty())
				return std::unexpected(missing);
			return layout;
		}

		using FrameStageFn = void (*)(void* self, int stage);
		using LevelInitFn = void (*)(void* self, const char* map);
		using LevelShutdownFn = void (*)(void* self);
		using GetMapFn = std::byte* (*)(void* entity);
		using GetObjectListFn = void* const* (*)(void* environment, int* count);
		using GetPositionFn = void (*)(void* object, math::Vector3f* position, float* angles);
		using SetPositionFn = void (*)(void* object, const math::Vector3f* position, const float* angles, bool teleport);
		using SetLocalOriginFn = void (*)(void* entity, const math::Vector3f* origin);
		using GetLocalPlayerFn = void* (*)();
		using GetAbsOriginFn = const math::Vector3f* (*)(void* entity);
		using GetEntityFn = void* (*)(void* list, int index);
		/// CBaseHandle has its own copy constructor, so MSVC passes it by address
		using GetEntityFromHandleFn = void* (*)(void* list, const std::uint32_t* handle);

		struct State
		{
			ClientBinary binary;
			Layout layout;
			ModuleImage image;
			/// Once client.dll has started
			void* entityList = nullptr;
			std::optional<Detour> detour;
			FrameStageFn frameStage = nullptr;
			std::optional<Detour> levelDetour;
			LevelInitFn levelInit = nullptr;
			std::optional<Detour> shutdownDetour;
			LevelShutdownFn levelShutdown = nullptr;
			/// The GMX level played last on a remote server, which nothing in this process needs once it's left
			std::weak_ptr<const level::Level> remoteLevel;
			std::ptrdiff_t history = -1;
			std::ptrdiff_t ropeNodes = -1;
			/// C_SpriteTrail's ring of steps: where, how many, how far apart
			std::ptrdiff_t trailSteps = -1;
			int trailStepCount = 0;
			std::ptrdiff_t trailStepSize = 0;
			float stockCoordinateLimit = 0.0f;
			/// Where each prediction map's positions are in its packed copies
			std::unordered_map<const std::byte*, std::vector<std::ptrdiff_t>> predicted;
			std::vector<FrameMovedFn> frameMoved;
			std::vector<RenderedFn> rendered;
			/// Where the local player is, in world space, as of this frame's start
			std::optional<math::Vector3d> player;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		template <class T>
		T& Field(void* object, std::ptrdiff_t offset)
		{
			return *reinterpret_cast<T*>(static_cast<std::byte*>(object) + offset);
		}

		template <class Fn>
		Fn Virtual(void* object, int slot)
		{
			return (*reinterpret_cast<Fn**>(object))[slot];
		}

		bool IsZero(const math::Vector3d& v)
		{
			return v.x == 0.0 && v.y == 0.0 && v.z == 0.0;
		}

		bool Inside(const math::Vector3d& p, const math::Vector3d& lo, const math::Vector3d& hi, double margin)
		{
			for (int axis = 0; axis < 3; ++axis)
			{
				if (p[axis] < lo[axis] - margin || p[axis] > hi[axis] + margin)
					return false;
			}
			return true;
		}

		math::Vector3f Shifted(const math::Vector3f& value, const math::Vector3d& delta)
		{
			return mirror::Narrow(math::Vector3d(value) - delta);
		}

		/// m_iv_vecOrigin: the Vector history whose value is the entity's m_vecOrigin
		std::ptrdiff_t HistoryOffset(State& state, void* entity)
		{
			if (state.history >= 0)
				return state.history;
			auto* origin = static_cast<std::byte*>(entity) + state.binary.localOrigin;
			auto value = state.layout.historyValue;
			for (std::ptrdiff_t at = 0; at + value + 8 <= HistorySearch; at += 8)
			{
				if (Field<const void*>(entity, at) == state.binary.vectorHistoryVTable && Field<std::byte*>(entity, at + value) == origin)
				{
					state.history = at;
					Log::Info("client frame: origin history at +{:#x}", at);
					return at;
				}
			}
			return -1;
		}

		void ShiftHistory(const Layout& layout, void* history, const math::Vector3d& delta)
		{
			auto* entries = Field<std::byte*>(history, layout.historyEntries);
			int capacity = Field<std::uint16_t>(history, layout.historyCapacity);
			int first = Field<std::uint16_t>(history, layout.historyFirst);
			int count = Field<std::uint16_t>(history, layout.historyCount);
			if (entries && capacity > 0)
			{
				for (int i = 0; i < count; ++i)
				{
					auto* value = reinterpret_cast<math::Vector3f*>(entries + ((first + i) % capacity) * layout.historyEntrySize + layout.historyEntryValue);
					*value = Shifted(*value, delta);
				}
			}
			if (auto* last = Field<math::Vector3f*>(history, layout.historyLastNetworked))
				*last = Shifted(*last, delta);
		}

		/// The packed offsets of a prediction map's origins, its bases' included
		const std::vector<std::ptrdiff_t>& PredictedOrigins(State& state, const std::byte* map)
		{
			auto [found, added] = state.predicted.try_emplace(map);
			if (!added)
				return found->second;
			const auto& layout = state.layout;
			for (auto* level = map; level; level = *reinterpret_cast<std::byte* const*>(level + layout.mapBase))
			{
				auto* fields = *reinterpret_cast<std::byte* const*>(level + layout.mapFields);
				int count = *reinterpret_cast<const int*>(level + layout.mapFieldCount);
				for (int i = 0; fields && i < count; ++i)
				{
					auto* field = fields + i * layout.fieldSize;
					int type = *reinterpret_cast<const int*>(field + layout.fieldType);
					auto* name = *reinterpret_cast<const char* const*>(field + layout.fieldName);
					if ((type != FieldVector && type != FieldPositionVector) || !name || std::string_view(name).find("Origin") == std::string_view::npos)
						continue;
					found->second.push_back(*reinterpret_cast<const int*>(field + layout.fieldPackedOffset));
					Log::Info("client frame: predicted {} at packed +{:#x}", name, found->second.back());
				}
			}
			return found->second;
		}

		/// Prediction puts these back before it predicts again
		void ShiftPrediction(State& state, void* entity, const math::Vector3d& delta)
		{
			const auto& b = state.binary;
			auto* original = Field<std::byte*>(entity, b.originalData);
			if (!original)
				return;
			auto* map = Virtual<GetMapFn>(entity, GetPredDescMapSlot)(entity);
			if (!map)
				return;
			const auto& origins = PredictedOrigins(state, map);
			auto shift = [&](std::byte* copy) {
				for (auto offset : origins)
				{
					auto* value = reinterpret_cast<math::Vector3f*>(copy + offset);
					*value = Shifted(*value, delta);
				}
			};
			shift(original);
			for (int slot = 0; slot < PredictionSlots; ++slot)
			{
				if (auto* copy = Field<std::byte*>(entity, b.intermediateData + slot * static_cast<std::ptrdiff_t>(sizeof(void*))))
					shift(copy);
			}
		}

		/// Where a rope keeps its node pointer: a pointer into the rope, a small count, then another pointer into it
		std::ptrdiff_t RopeNodesOffset(State& state, void* rope)
		{
			if (state.ropeNodes >= 0)
				return state.ropeNodes;
			auto* base = static_cast<std::byte*>(rope);
			auto inside = [&](const std::byte* pointer, std::ptrdiff_t after) {
				return pointer > base + after && pointer < base + RopeSearchTo;
			};
			const auto& layout = state.layout;
			for (std::ptrdiff_t at = RopeSearchFrom; at + layout.ropeSprings + 8 <= RopeSearchTo; at += 8)
			{
				auto* nodes = Field<std::byte*>(rope, at);
				int count = Field<int>(rope, at + layout.ropeNodeCount);
				auto* springs = Field<std::byte*>(rope, at + layout.ropeSprings);
				if (inside(nodes, at) && count >= 2 && count <= RopeMaxNodes && inside(springs, at) &&
					springs >= nodes + count * static_cast<std::ptrdiff_t>(layout.ropeNodeSize))
				{
					state.ropeNodes = at;
					Log::Info("client frame: rope nodes at +{:#x}", at);
					return at;
				}
			}
			return -1;
		}

		/// A rope's simulated nodes, which are world points and not its entity's
		void ShiftRope(State& state, void* rope, const math::Vector3d& delta)
		{
			auto at = RopeNodesOffset(state, rope);
			if (at < 0)
				return;
			auto* nodes = Field<std::byte*>(rope, at);
			int count = Field<int>(rope, at + state.layout.ropeNodeCount);
			for (int i = 0; nodes && i < count && i < RopeMaxNodes; ++i)
			{
				auto* node = reinterpret_cast<math::Vector3f*>(nodes + i * state.layout.ropeNodeSize);
				for (int vector = 0; vector < 3; ++vector)
					node[vector] = Shifted(node[vector], delta);
			}
		}

		/// A sprite trail's steps, which are world points and not its entity's. Unused ones are written before they're read
		void ShiftTrail(State& state, void* trail, const math::Vector3d& delta)
		{
			if (state.trailSteps < 0)
				return;
			for (int i = 0; i < state.trailStepCount; ++i)
			{
				auto& step = Field<math::Vector3f>(trail, state.trailSteps + i * state.trailStepSize);
				step = Shifted(step, delta);
			}
		}

		bool HasParent(State& state, void* entity)
		{
			auto handle = Field<std::uint32_t>(entity, state.binary.moveParent);
			if (handle == InvalidHandle)
				return false;
			auto* list = state.entityList;
			return Virtual<GetEntityFromHandleFn>(list, GetClientEntityFromHandleSlot)(list, &handle) != nullptr;
		}

		void ShiftEntity(State& state, void* entity, int index, const math::Vector3d& frame, const math::Vector3d& delta)
		{
			const auto& b = state.binary;
			// Lua's render origin and clip plane are world space, parent or not
			if (Field<bool>(entity, b.renderOriginSet))
				Field<math::Vector3f>(entity, b.renderOrigin) = Shifted(Field<math::Vector3f>(entity, b.renderOrigin), delta);
			auto normal = math::Vector3d(Field<math::Vector3f>(entity, b.renderClipNormal));
			auto& distance = Field<float>(entity, b.renderClipDistance);
			distance = mirror::Narrow(distance - math::Dot(normal, delta));
			if (HasParent(state, entity))
				return;
			// What the client has may be the float of a far world position, from before the frame came out to it. The
			// server's double puts the network origin exactly in the new frame, and the rest moves with it. Not when
			// the network origin isn't what was received any more: prediction has written it
			auto shift = delta;
			if (auto received = engine::LastReceivedOrigin(index); received && received->world && received->field > 0)
			{
				auto& network = Field<math::Vector3f>(entity, received->field);
				auto exact = mirror::Narrow(received->value - frame);
				if (mirror::SameBits(network, mirror::Narrow(received->value - (frame - delta))))
				{
					shift = delta - (math::Vector3d(exact) - math::Vector3d(Shifted(network, delta)));
					network = exact;
				}
				else
					network = Shifted(network, delta);
			}
			if (auto history = HistoryOffset(state, entity); history >= 0)
				ShiftHistory(state.layout, static_cast<std::byte*>(entity) + history, shift);
			ShiftPrediction(state, entity, shift);
			auto local = Shifted(Field<math::Vector3f>(entity, b.localOrigin), shift);
			reinterpret_cast<SetLocalOriginFn>(b.setLocalOrigin)(entity, &local);
		}

		/// Client physics (ragdolls, gibs, client props) and the map's own collision all move with the frame
		int ShiftPhysics(State& state, const math::Vector3d& delta)
		{
			auto* environment = *reinterpret_cast<void**>(state.binary.physicsEnvironmentGlobal);
			if (!environment)
				return 0;
			int count = 0;
			auto* const* objects = Virtual<GetObjectListFn>(environment, GetObjectListSlot)(environment, &count);
			for (int i = 0; objects && i < count; ++i)
			{
				auto* object = objects[i];
				math::Vector3f position;
				float angles[3];
				Virtual<GetPositionFn>(object, GetPositionSlot)(object, &position, angles);
				auto moved = Shifted(position, delta);
				Virtual<SetPositionFn>(object, SetPositionSlot)(object, &moved, angles, true);
			}
			return count;
		}

		void MoveFrame(State& state, const math::Vector3d& from, const math::Vector3d& to)
		{
			auto delta = to - from;
			engine::SetClientFrame(to);
			auto* list = state.entityList;
			auto getEntity = Virtual<GetEntityFn>(list, GetClientEntitySlot);
			int shifted = 0;
			for (int index = 0; index < EntityEntries; ++index)
			{
				auto* entity = getEntity(list, index);
				if (!entity || !platform::DerivesFrom(entity, "C_BaseEntity"))
					continue;
				ShiftEntity(state, entity, index, to, delta);
				if (platform::DerivesFrom(entity, "C_RopeKeyframe"))
					ShiftRope(state, entity, delta);
				else if (platform::DerivesFrom(entity, "C_SpriteTrail"))
					ShiftTrail(state, entity, delta);
				++shifted;
			}
			int objects = ShiftPhysics(state, delta);
			engine::RenarrowReceived();
			Log::Info("client frame: moved to {:.0f} {:.0f} {:.0f}, {} entities and {} physics objects shifted", to.x, to.y, to.z, shifted,
				objects);
			for (auto moved : state.frameMoved)
				moved(from, to);
		}

		void Update(State& state)
		{
			if (!engine::WideOrigins())
			{
				if (engine::ClientFrame())
				{
					engine::SetClientFrame(std::nullopt);
					*reinterpret_cast<float*>(state.binary.coordinateLimit) = state.stockCoordinateLimit;
					Log::Info("client frame: off");
				}
				// a stock server: what a GMX world left behind, its drawing and physics, goes
				vphysics::UpdateClientLevelPhysics();
				UpdateLevelRenderer();
				UpdateModelLighting();
				return;
			}
			auto frame = engine::ClientFrame();
			if (!frame)
			{
				engine::SetClientFrame(math::Vector3d{});
				auto& limit = *reinterpret_cast<float*>(state.binary.coordinateLimit);
				state.stockCoordinateLimit = limit;
				limit = FrameCoordinateLimit;
				Log::Info("client frame: on, at the origin");
				return;
			}
			auto* player = reinterpret_cast<GetLocalPlayerFn>(state.binary.getLocalPlayer)();
			if (!player)
			{
				// out of a game, what the level it forgot left behind goes
				if (!level::CurrentLevel())
				{
					vphysics::UpdateClientLevelPhysics();
					UpdateLevelRenderer();
					UpdateModelLighting();
				}
				return;
			}
			if (engine::CurrentServer().kind != engine::ServerKind::Local)
				state.remoteLevel = level::CurrentLevel();
			auto* abs = Virtual<GetAbsOriginFn>(player, GetAbsOriginSlot)(player);
			auto position = math::Vector3d(*abs) + *frame;
			state.player = position;
			vphysics::UpdateClientLevelPhysics(position);
			UpdateLevelRenderer();
			UpdateModelLighting();
			std::optional<std::pair<math::Vector3d, math::Vector3d>> map;
			if (auto bounds = engine::MapBounds())
				map = std::pair{bounds->min, bounds->max};
			auto next = FrameFor(position, *frame, map);
			if (next != *frame)
				MoveFrame(state, *frame, next);
		}

		/// A new level's world, physics and entities are made in world space: the frame goes back to the origin first
		void LevelInitHook(void* self, const char* map)
		{
			auto& state = Current();
			if (auto frame = engine::ClientFrame(); frame && !IsZero(*frame))
			{
				engine::SetClientFrame(math::Vector3d{});
				Log::Info("client frame: back at the origin for a new level");
			}
			engine::ForgetReceived();
			state.player.reset();
			state.levelInit(self, map);
		}

		/// A remote server's level goes with the client's. A local server's stays until the next map: the server uses it
		/// too. Not one a new map has put in its place already
		void LevelShutdownHook(void* self)
		{
			auto& state = Current();
			state.levelShutdown(self);
			auto played = state.remoteLevel.lock();
			state.remoteLevel.reset();
			if (!played)
				return;
			if (played == level::CurrentLevel())
				engine::ForgetMapBounds();
			engine::ForgetLevel(played.get());
			played.reset();
			if (level::CurrentLevel())
				return;
			ReleaseDetailObjects();
			vphysics::UpdateClientLevelPhysics();
			UpdateLevelRenderer();
			UpdateModelLighting();
		}

		void FrameStageHook(void* self, int stage)
		{
			auto& state = Current();
			if (!state.entityList)
			{
				if (auto list = EntityList(state.image))
					state.entityList = *list;
			}
			if (stage == FrameStart && state.entityList)
				Update(state);
			state.frameStage(self, stage);
			if (stage == RenderEnd && state.player)
			{
				if (auto frame = engine::ClientFrame())
				{
					for (auto rendered : state.rendered)
						rendered(*frame, *state.player);
				}
			}
		}
	}

	void OnFrameMoved(FrameMovedFn moved)
	{
		Current().frameMoved.push_back(moved);
	}

	void OnRendered(RenderedFn rendered)
	{
		Current().rendered.push_back(rendered);
	}

	math::Vector3d FrameFor(const math::Vector3d& position, const math::Vector3d& current,
		const std::optional<std::pair<math::Vector3d, math::Vector3d>>& map)
	{
		if (!map)
			return current;
		const auto& [lo, hi] = *map;
		// back to the origin a little further in than it left, so it doesn't flip at the edge
		double margin = IsZero(current) ? MapMargin : MapMargin - FrameStep / 2;
		if (Inside(position, lo, hi, margin))
			return {};
		if (!IsZero(current))
		{
			bool near = true;
			for (int axis = 0; axis < 3; ++axis)
				near = near && std::abs(position[axis] - current[axis]) <= FrameReach;
			if (near)
				return current;
		}
		math::Vector3d snapped;
		for (int axis = 0; axis < 3; ++axis)
			snapped[axis] = std::round(position[axis] / FrameStep) * FrameStep;
		return snapped;
	}

	std::expected<void, std::string> ClientFramePatch::Apply(const ModuleImage& image)
	{
		auto binary = ClientBinary::Shared(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto layout = ResolveLayout();
		if (!layout)
			return std::unexpected(layout.error());
		auto& state = Current();
		state.binary = *binary;
		state.layout = *layout;
		vphysics::SetClientEnvironment(reinterpret_cast<void* const*>(state.binary.physicsEnvironmentGlobal));
		if (auto renderer = InstallLevelRenderer(); !renderer)
			return renderer;
		if (auto water = InstallSeaWater(); !water)
			return water;
		state.image = image;
		Log::Info("client frame: m_vecOrigin +{:#x}, m_vecAbsOrigin +{:#x}, move parent +{:#x}", binary->localOrigin,
			binary->absOrigin, binary->moveParent);

		if (auto steps = sites::TrailSteps.Resolve(image))
		{
			auto at = steps->Match();
			state.trailSteps = ReadAt<std::int32_t>(at + sites::TrailStepsDisplacement);
			state.trailStepCount = ReadAt<std::uint8_t>(at + sites::TrailMaskByte) + 1;
			state.trailStepSize = std::ptrdiff_t{1} << ReadAt<std::uint8_t>(at + sites::TrailShiftByte);
		}
		else
			Log::Warning("client frame: sprite trails stay behind when the frame moves: {}", steps.error());

		auto level = Detour::Create(reinterpret_cast<void*>(binary->levelInitPreEntity), reinterpret_cast<void*>(&LevelInitHook));
		if (!level)
			return std::unexpected(level.error());
		state.levelInit = level->Original<LevelInitFn>();
		if (auto enabled = level->Enable(); !enabled)
			return enabled;
		state.levelDetour = std::move(*level);

		auto shutdown = Detour::Create(reinterpret_cast<void*>(binary->levelShutdown), reinterpret_cast<void*>(&LevelShutdownHook));
		if (!shutdown)
			return std::unexpected(shutdown.error());
		state.levelShutdown = shutdown->Original<LevelShutdownFn>();
		if (auto enabled = shutdown->Enable(); !enabled)
			return enabled;
		state.shutdownDetour = std::move(*shutdown);

		auto detour = Detour::Create(reinterpret_cast<void*>(binary->frameStageNotify), reinterpret_cast<void*>(&FrameStageHook));
		if (!detour)
			return std::unexpected(detour.error());
		state.frameStage = detour->Original<FrameStageFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour = std::move(*detour);
		return {};
	}
}
