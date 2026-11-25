#include "gmx/vphysics/position_patch.h"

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
			VPhysicsBinary::SetPositionFn original = nullptr;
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
			if (!IsFar(math::Vector3d(requested)))
				return state.original(object, position, angles, teleport);

			auto behind = Behind(state, object, requested);
			if (!behind)
				return state.original(object, position, angles, teleport);

			DoublePhysicsObjects()->SetPosition(static_cast<GamePhysicsObject*>(object), *behind,
				math::Angle{angles[0], angles[1], angles[2]}, teleport);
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

		auto& state = Current();
		state.binary = *binary;
		state.original = detour->Original<VPhysicsBinary::SetPositionFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		return {};
	}
}
