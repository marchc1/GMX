#include "gmx/vphysics/position_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/mirror/mirror.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/vphysics_binary.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <atomic>
#include <optional>

namespace gmx::vphysics
{
	namespace
	{
		struct State
		{
			VPhysicsBinary binary;
			std::optional<Detour> detour;
			std::optional<Detour> getDetour;
			VPhysicsBinary::SetPositionFn original = nullptr;
			VPhysicsBinary::GetPositionFn originalGet = nullptr;
			std::atomic<GameDataPosition> provider = nullptr;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		math::Vector3f FloatsAt(const float* v)
		{
			return {v[0], v[1], v[2]};
		}

		/// The double this float position stands for, when it stands for one
		std::optional<math::Vector3d> Behind(State& state, void* object, const math::Vector3f& position)
		{
			auto objects = DoublePhysicsObjects();
			if (!objects)
				return std::nullopt;

			// GetPosition handed back unchanged: the object stays where it is
			float current[3];
			state.binary.getPosition(object, current, nullptr);
			if (mirror::SameBits(FloatsAt(current), position))
				return objects->GetPosition(static_cast<GamePhysicsObject*>(object)).position;

			auto provider = state.provider.load();
			if (!provider)
				return std::nullopt;
			auto gameData = ReadAt<void*>(reinterpret_cast<std::uintptr_t>(object) + state.binary.gameDataOffset);
			return gameData ? provider(gameData, position) : std::nullopt;
		}

		void SetPositionHook(void* object, const float* position, const float* angles, bool teleport)
		{
			auto& state = Current();
			auto requested = FloatsAt(position);
			auto frame = engine::FrameOrigin();
			if (!frame && !IsFar(math::Vector3d(requested)))
				return state.original(object, position, angles, teleport);

			auto behind = Behind(state, object, requested);
			if (!behind && frame)
				behind = *frame + math::Vector3d(requested);
			if (!behind)
				return state.original(object, position, angles, teleport);

			DoublePhysicsObjects()->SetPosition(static_cast<GamePhysicsObject*>(object), *behind,
				math::Angle{angles[0], angles[1], angles[2]}, teleport);
		}

		void GetPositionHook(void* object, float* position, float* angles)
		{
			auto& state = Current();
			state.originalGet(object, position, angles);
			auto frame = engine::FrameOrigin();
			auto objects = DoublePhysicsObjects();
			if (!frame || !position || !objects)
				return;
			auto relative = mirror::Narrow(objects->GetPosition(static_cast<GamePhysicsObject*>(object)).position - *frame);
			position[0] = relative.x;
			position[1] = relative.y;
			position[2] = relative.z;
		}
	}

	std::optional<math::Vector3d> EntityOriginBehind(GamePhysicsObject* object, const math::Vector3f& position)
	{
		auto& state = Current();
		auto provider = state.provider.load();
		if (!provider || !object)
			return std::nullopt;
		auto gameData = ReadAt<void*>(reinterpret_cast<std::uintptr_t>(object) + state.binary.gameDataOffset);
		return gameData ? provider(gameData, position) : std::nullopt;
	}

	void SetGameDataPosition(GameDataPosition provider)
	{
		Current().provider = provider;
	}

	std::expected<void, std::string> PositionPatch::Apply(const ModuleImage& image)
	{
		auto binary = VPhysicsBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());

		auto detour = Detour::Create(reinterpret_cast<void*>(binary->setPosition), reinterpret_cast<void*>(&SetPositionHook));
		if (!detour)
			return std::unexpected(detour.error());

		auto getDetour = Detour::Create(reinterpret_cast<void*>(binary->getPosition), reinterpret_cast<void*>(&GetPositionHook));
		if (!getDetour)
			return std::unexpected(getDetour.error());

		auto& state = Current();
		state.binary = *binary;
		state.original = detour->Original<VPhysicsBinary::SetPositionFn>();
		state.originalGet = getDetour->Original<VPhysicsBinary::GetPositionFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		if (auto enabled = getDetour->Enable(); !enabled)
			return enabled;
		state.getDetour.emplace(std::move(*getDetour));
		return {};
	}
}
