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
			std::optional<Detour> matrixDetour;
			VPhysicsBinary::GetPositionMatrixFn originalMatrix = nullptr;
			std::optional<Detour> setMatrixDetour;
			VPhysicsBinary::SetPositionMatrixFn originalSetMatrix = nullptr;
			VPhysicsBinary::SetPositionFn original = nullptr;
			VPhysicsBinary::GetPositionFn originalGet = nullptr;
			std::atomic<GameDataPosition> provider = nullptr;
			std::atomic<FrameRelative> frameRelative = nullptr;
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

		/// In a frame, and made in it: already relative
		std::optional<math::Vector3d> FrameFor(const State& state, const void* object)
		{
			auto frame = engine::FrameOrigin();
			auto relative = state.frameRelative.load();
			if (frame && relative && relative(object))
				return std::nullopt;
			return frame;
		}

		bool StockInFrame(const State& state, const void* object)
		{
			auto relative = state.frameRelative.load();
			return engine::FrameOrigin() && relative && relative(object);
		}

		void SetPositionHook(void* object, const float* position, const float* angles, bool teleport)
		{
			auto& state = Current();
			if (StockInFrame(state, object))
				return state.original(object, position, angles, teleport);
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

		void SetPositionMatrixHook(void* object, const float* matrix, bool teleport)
		{
			auto& state = Current();
			if (StockInFrame(state, object))
				return state.originalSetMatrix(object, matrix, teleport);
			math::Vector3f requested{matrix[3], matrix[7], matrix[11]};
			auto frame = engine::FrameOrigin();
			auto objects = DoublePhysicsObjects();
			auto* game = static_cast<GamePhysicsObject*>(object);
			if ((!frame && !IsFar(math::Vector3d(requested))) || !objects || objects->Shadowed(game))
				return state.originalSetMatrix(object, matrix, teleport);

			auto behind = Behind(state, object, requested);
			if (!behind && frame)
				behind = *frame + math::Vector3d(requested);
			if (!behind)
				return state.originalSetMatrix(object, matrix, teleport);
			objects->SetPositionMatrix(game, matrix, *behind, teleport);
		}

		void GetPositionMatrixHook(void* object, float* matrix)
		{
			auto& state = Current();
			state.originalMatrix(object, matrix);
			auto frame = FrameFor(state, object);
			auto objects = DoublePhysicsObjects();
			if (!frame || !matrix || !objects)
				return;
			auto relative = mirror::Narrow(objects->GetPosition(static_cast<GamePhysicsObject*>(object)).position - *frame);
			matrix[3] = relative.x;
			matrix[7] = relative.y;
			matrix[11] = relative.z;
		}

		void GetPositionHook(void* object, float* position, float* angles)
		{
			auto& state = Current();
			state.originalGet(object, position, angles);
			auto frame = FrameFor(state, object);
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

	void SetFrameRelative(FrameRelative test)
	{
		Current().frameRelative = test;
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

		auto matrixDetour =
			Detour::Create(reinterpret_cast<void*>(binary->getPositionMatrix), reinterpret_cast<void*>(&GetPositionMatrixHook));
		if (!matrixDetour)
			return std::unexpected(matrixDetour.error());
		auto setMatrixDetour =
			Detour::Create(reinterpret_cast<void*>(binary->setPositionMatrix), reinterpret_cast<void*>(&SetPositionMatrixHook));
		if (!setMatrixDetour)
			return std::unexpected(setMatrixDetour.error());

		auto& state = Current();
		state.binary = *binary;
		state.originalMatrix = matrixDetour->Original<VPhysicsBinary::GetPositionMatrixFn>();
		state.originalSetMatrix = setMatrixDetour->Original<VPhysicsBinary::SetPositionMatrixFn>();
		state.original = detour->Original<VPhysicsBinary::SetPositionFn>();
		state.originalGet = getDetour->Original<VPhysicsBinary::GetPositionFn>();
		if (auto enabled = detour->Enable(); !enabled)
			return enabled;
		state.detour.emplace(std::move(*detour));
		if (auto enabled = getDetour->Enable(); !enabled)
			return enabled;
		state.getDetour.emplace(std::move(*getDetour));
		if (auto enabled = matrixDetour->Enable(); !enabled)
			return enabled;
		state.matrixDetour.emplace(std::move(*matrixDetour));
		if (auto enabled = setMatrixDetour->Enable(); !enabled)
			return enabled;
		state.setMatrixDetour.emplace(std::move(*setMatrixDetour));
		return {};
	}
}
