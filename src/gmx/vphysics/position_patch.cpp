#include "gmx/vphysics/position_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/memory/signature.h"
#include "gmx/memory/code.h"
#include "gmx/mirror/mirror.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/vphysics_binary.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <atomic>
#include <cstdint>
#include <format>
#include <optional>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		// IPhysicsObject's calls taking a world point
		constexpr int GetVelocityAtPointSlot = 53;
		constexpr int ApplyForceOffsetSlot = 60;
		constexpr int CalculateForceOffsetSlot = 62;
		constexpr int CalculateVelocityOffsetSlot = 63;
		// GetShadowPosition: where the object will be at the next PSI, from its core
		constexpr int GetShadowPositionSlot = 69;
		constexpr const char* GetShadowPositionPattern = "48 89 5C 24 08 57 48 81 EC A0 00 00 00 48 8B 49 10 48 8B DA 49 8B F8";

		using GetVelocityAtPointFn = void (*)(void* object, const float* point, float* velocity);
		using ApplyForceOffsetFn = void (*)(void* object, const float* force, const float* point);
		using CalculateOffsetFn = void (*)(void* object, const float* force, const float* point, float* linear, float* angular);
		using GetShadowPositionFn = int (*)(void* object, float* position, float* angles);

		/// Whether it starts by loading the inches to metres scale, as the point calls do
		bool ScalesToMetres(std::uintptr_t function)
		{
			constexpr std::size_t Reach = 0x30;
			for (std::size_t at = 0; at + 8 <= Reach; ++at)
			{
				auto code = function + at;
				// movss xmm, [rip + disp32]
				if (ReadAt<std::uint8_t>(code) != 0xF3 || ReadAt<std::uint8_t>(code + 1) != 0x0F || ReadAt<std::uint8_t>(code + 2) != 0x10
					|| (ReadAt<std::uint8_t>(code + 3) & 0xC7) != 0x05)
					continue;
				auto scale = ReadAt<float>(code + 8 + ReadAt<std::int32_t>(code + 4));
				return scale == 0.0254f;
			}
			return false;
		}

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
			std::vector<Detour> pointDetours;
			GetVelocityAtPointFn originalVelocityAtPoint = nullptr;
			ApplyForceOffsetFn originalApplyForceOffset = nullptr;
			CalculateOffsetFn originalForceOffset = nullptr;
			CalculateOffsetFn originalVelocityOffset = nullptr;
			GetShadowPositionFn originalShadowPosition = nullptr;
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

		/// In a frame the point is relative to it. These only use the point minus the core's position
		template <class Call>
		void CoreInFrame(void* object, Call call)
		{
			auto frame = FrameFor(Current(), object);
			auto objects = DoublePhysicsObjects();
			if (!frame || !objects)
				return call();
			auto relative = objects->RelativeTo(static_cast<GamePhysicsObject*>(object), *frame);
			call();
		}

		void GetVelocityAtPointHook(void* object, const float* point, float* velocity)
		{
			CoreInFrame(object, [&] { Current().originalVelocityAtPoint(object, point, velocity); });
		}

		void ApplyForceOffsetHook(void* object, const float* force, const float* point)
		{
			CoreInFrame(object, [&] { Current().originalApplyForceOffset(object, force, point); });
		}

		void CalculateForceOffsetHook(void* object, const float* force, const float* point, float* linear, float* angular)
		{
			CoreInFrame(object, [&] { Current().originalForceOffset(object, force, point, linear, angular); });
		}

		void CalculateVelocityOffsetHook(void* object, const float* force, const float* point, float* linear, float* angular)
		{
			CoreInFrame(object, [&] { Current().originalVelocityOffset(object, force, point, linear, angular); });
		}

		int GetShadowPositionHook(void* object, float* position, float* angles)
		{
			int result = 0;
			CoreInFrame(object, [&] { result = Current().originalShadowPosition(object, position, angles); });
			return result;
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

		auto pointHook = [&]<class Fn>(int slot, Fn hook, Fn& original) -> std::expected<void, std::string>
		{
			auto function = binary->objectVTable[slot];
			if (!ScalesToMetres(function))
				return std::unexpected(std::format("IPhysicsObject slot {} doesn't look like a world point call", slot));
			auto detour = Detour::Create(reinterpret_cast<void*>(function), reinterpret_cast<void*>(hook));
			if (!detour)
				return std::unexpected(detour.error());
			original = detour->Original<Fn>();
			if (auto enabled = detour->Enable(); !enabled)
				return enabled;
			state.pointDetours.push_back(std::move(*detour));
			return {};
		};
		auto shadowPattern = Signature::Parse(GetShadowPositionPattern);
		auto shadowPosition = binary->objectVTable[GetShadowPositionSlot];
		if (!shadowPattern || !shadowPattern->MatchesStartOf({reinterpret_cast<const std::byte*>(shadowPosition), 0x20}))
			return std::unexpected("IPhysicsObject::GetShadowPosition doesn't look as expected");
		auto shadowDetour = Detour::Create(reinterpret_cast<void*>(shadowPosition), reinterpret_cast<void*>(&GetShadowPositionHook));
		if (!shadowDetour)
			return std::unexpected(shadowDetour.error());
		state.originalShadowPosition = shadowDetour->Original<GetShadowPositionFn>();
		if (auto enabled = shadowDetour->Enable(); !enabled)
			return enabled;
		state.pointDetours.push_back(std::move(*shadowDetour));

		for (auto hooked : {
				 pointHook(GetVelocityAtPointSlot, &GetVelocityAtPointHook, state.originalVelocityAtPoint),
				 pointHook(ApplyForceOffsetSlot, &ApplyForceOffsetHook, state.originalApplyForceOffset),
				 pointHook(CalculateForceOffsetSlot, &CalculateForceOffsetHook, state.originalForceOffset),
				 pointHook(CalculateVelocityOffsetSlot, &CalculateVelocityOffsetHook, state.originalVelocityOffset),
			 })
		{
			if (!hooked)
				return hooked;
		}
		return {};
	}
}
