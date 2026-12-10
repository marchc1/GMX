#include "gmx/vphysics/position_patch.h"

#include "gmx/engine/double_queries.h"
#include "gmx/hooking/detour.h"
#include "gmx/math/transform.h"
#include "gmx/memory/code.h"
#include "gmx/mirror/mirror.h"
#include "gmx/vphysics/client_world.h"
#include "gmx/vphysics/constraint_frames.h"
#include "gmx/vphysics/position_sites.h"
#include "gmx/vphysics/vphysics_binary.h"
#include "gmx/vphysics/vphysics_patch.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <format>
#include <optional>
#include <tuple>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		using GetVelocityAtPointFn = void (*)(void* object, const float* point, float* velocity);
		using ApplyForceOffsetFn = void (*)(void* object, const float* force, const float* point);
		using CalculateOffsetFn = void (*)(void* object, const float* force, const float* point, float* linear, float* angular);
		using GetShadowPositionFn = int (*)(void* object, float* position, float* angles);
		using GetContactPointFn = bool (*)(void* object, float* point, void** other);
		/// LocalToWorld(out world, local) and WorldToLocal(out local, world)
		using LocalToWorldFn = void (*)(void* object, float* out, const float* in);
		/// IPhysicsFrictionSnapshot::GetContactPoint(Vector& out) and GetObject(int index)
		using SnapshotPointFn = void (*)(void* snapshot, float* out);
		using SnapshotObjectFn = void* (*)(void* snapshot, int index);
		constexpr int SnapshotObjectSlot = 2;
		constexpr int SnapshotPointSlot = 4;

		/// Whether it starts by loading the inches to metres scale, as the point calls do
		bool ScalesToMetres(std::uintptr_t function)
		{
#if defined(_WIN32)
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
#else
			// GCC takes g_PhysicsUnits' address (lea reg, [rip + disp32]) and reads its first float, the scale. ApplyForceOffset
			// asks IsMoveable first: its lea is at +0x30
			constexpr std::size_t Reach = 0x40;
			for (std::size_t at = 0; at + 7 <= Reach; ++at)
			{
				auto code = function + at;
				if ((ReadAt<std::uint8_t>(code) & 0xFB) != 0x48 || ReadAt<std::uint8_t>(code + 1) != 0x8D
					|| (ReadAt<std::uint8_t>(code + 2) & 0xC7) != 0x05)
					continue;
				auto scale = ReadAt<float>(code + 7 + ReadAt<std::int32_t>(code + 3));
				if (scale == 0.0254f)
					return true;
			}
			return false;
#endif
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
			GetContactPointFn originalContactPoint = nullptr;
			LocalToWorldFn originalLocalToWorld = nullptr;
			LocalToWorldFn originalWorldToLocal = nullptr;
			SnapshotPointFn originalSnapshotPoint = nullptr;
			const std::uintptr_t* snapshotVTable = nullptr;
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

		math::Matrix3x4d AsDouble(const float* matrix)
		{
			math::Matrix3x4f floats;
			std::memcpy(floats.m, matrix, sizeof(floats.m));
			return math::Matrix3x4d::FromFloat(floats);
		}

		/// A matrix3x4_t's rotation
		math::Angle AnglesOf(const float* matrix)
		{
			return math::MatrixAngles(AsDouble(matrix));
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

			// the provider knows the server's entities
			if (IsClientObject(object))
				return std::nullopt;
			auto provider = state.provider.load();
			if (!provider)
				return std::nullopt;
			auto gameData = ReadAt<void*>(reinterpret_cast<std::uintptr_t>(object) + state.binary.gameDataOffset);
			return gameData ? provider(gameData, position) : std::nullopt;
		}

		/// The frame a call from caller on an object is relative to: the client frame for the game's calls on the client's
		/// objects, none for vphysics' own, else this thread's
		std::optional<math::Vector3d> FrameOf(const void* object, const void* caller)
		{
			if (IsClientObject(object))
				return ClientObjectFrame(object, caller);
			return engine::ThreadFrame();
		}

		/// As FrameOf. In a frame, and made in it: already relative
		std::optional<math::Vector3d> FrameFor(const State& state, const void* object, const void* caller)
		{
			if (IsClientObject(object))
				return ClientObjectFrame(object, caller);
			auto frame = engine::ThreadFrame();
			auto relative = state.frameRelative.load();
			if (frame && relative && relative(object))
				return std::nullopt;
			return frame;
		}

		bool StockInFrame(const State& state, const void* object)
		{
			auto relative = state.frameRelative.load();
			return engine::ThreadFrame() && relative && relative(object) && !IsClientObject(object);
		}

		void SetPositionHook(void* object, const float* position, const float* angles, bool teleport)
		{
			auto& state = Current();
			if (StockInFrame(state, object))
				return state.original(object, position, angles, teleport);
			auto requested = FloatsAt(position);
			auto frame = FrameOf(object, GMX_CALLER());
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
			auto* caller = GMX_CALLER();
			auto frame = FrameOf(object, caller);
			auto objects = DoublePhysicsObjects();
			auto* game = static_cast<GamePhysicsObject*>(object);
			if (!objects || (!frame && !IsFar(math::Vector3d(requested))))
				return state.originalSetMatrix(object, matrix, teleport);
			// the double matrix call isn't for shadowed objects: a client's goes as a position and angles
			if (objects->Shadowed(game))
			{
				if (!ClientObjectFrame(object, caller))
					return state.originalSetMatrix(object, matrix, teleport);
				return objects->SetPosition(game, *frame + math::Vector3d(requested), AnglesOf(matrix), teleport);
			}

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
			auto frame = FrameFor(state, object, GMX_CALLER());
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
			auto frame = FrameFor(state, object, GMX_CALLER());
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
		void CoreInFrame(void* object, const void* caller, Call call)
		{
			auto frame = FrameFor(Current(), object, caller);
			auto objects = DoublePhysicsObjects();
			if (!frame || !objects)
				return call();
			auto relative = objects->RelativeTo(static_cast<GamePhysicsObject*>(object), *frame);
			call();
		}

		void GetVelocityAtPointHook(void* object, const float* point, float* velocity)
		{
			CoreInFrame(object, GMX_CALLER(), [&] { Current().originalVelocityAtPoint(object, point, velocity); });
		}

		void ApplyForceOffsetHook(void* object, const float* force, const float* point)
		{
			CoreInFrame(object, GMX_CALLER(), [&] { Current().originalApplyForceOffset(object, force, point); });
		}

		void CalculateForceOffsetHook(void* object, const float* force, const float* point, float* linear, float* angular)
		{
			CoreInFrame(object, GMX_CALLER(), [&] { Current().originalForceOffset(object, force, point, linear, angular); });
		}

		void CalculateVelocityOffsetHook(void* object, const float* force, const float* point, float* linear, float* angular)
		{
			CoreInFrame(object, GMX_CALLER(), [&] { Current().originalVelocityOffset(object, force, point, linear, angular); });
		}

		int GetShadowPositionHook(void* object, float* position, float* angles)
		{
			int result = 0;
			CoreInFrame(object, GMX_CALLER(), [&] { result = Current().originalShadowPosition(object, position, angles); });
			return result;
		}

#if defined(_WIN32)
		/// The point comes out of IVP's floats in the world: a client's object's goes back relative to the client frame
		bool GetContactPointHook(void* object, float* point, void** other)
		{
			bool found = Current().originalContactPoint(object, point, other);
			if (!found || !point)
				return found;
			if (auto frame = ClientObjectFrame(object, GMX_CALLER()))
			{
				auto relative = mirror::Narrow(math::Vector3d(FloatsAt(point)) - *frame);
				point[0] = relative.x;
				point[1] = relative.y;
				point[2] = relative.z;
			}
			return found;
		}

		/// A friction snapshot's contact point comes out of IVP's floats in the world too
		void SnapshotPointHook(void* snapshot, float* out)
		{
			auto& state = Current();
			state.originalSnapshotPoint(snapshot, out);
			auto* object = reinterpret_cast<SnapshotObjectFn>(state.snapshotVTable[SnapshotObjectSlot])(snapshot, 0);
			if (auto frame = ClientObjectFrame(object, GMX_CALLER()); frame && out)
			{
				auto relative = mirror::Narrow(math::Vector3d(FloatsAt(out)) - *frame);
				out[0] = relative.x;
				out[1] = relative.y;
				out[2] = relative.z;
			}
		}

		/// CPhysicsFrictionSnapshot's vtable, from CreateFrictionSnapshot: mov rcx, [rcx + disp8] and a jmp to the maker,
		/// which loads it (lea rax, [rip + disp32]) before anything else does
		const std::uintptr_t* SnapshotVTable(std::uintptr_t createSnapshot)
		{
			if (ReadAt<std::uint8_t>(createSnapshot) != 0x48 || ReadAt<std::uint8_t>(createSnapshot + 1) != 0x8B ||
				ReadAt<std::uint8_t>(createSnapshot + 2) != 0x49 || ReadAt<std::uint8_t>(createSnapshot + 4) != 0xE9)
				return nullptr;
			auto maker = createSnapshot + 9 + ReadAt<std::int32_t>(createSnapshot + 5);
			constexpr std::size_t Reach = 0x40;
			for (std::size_t at = 0; at + 7 <= Reach; ++at)
			{
				auto code = maker + at;
				if (ReadAt<std::uint8_t>(code) == 0x48 && ReadAt<std::uint8_t>(code + 1) == 0x8D && ReadAt<std::uint8_t>(code + 2) == 0x05)
					return reinterpret_cast<const std::uintptr_t*>(code + 7 + ReadAt<std::int32_t>(code + 3));
			}
			return nullptr;
		}

		/// Its matrix with the rotation as stock has it and the origin in double, in the world
		math::Matrix3x4d WorldMatrix(const State& state, void* object)
		{
			float matrix[12];
			state.originalMatrix(object, matrix);
			auto world = AsDouble(matrix);
			auto origin = DoublePhysicsObjects()->GetPosition(static_cast<GamePhysicsObject*>(object)).position;
			world.m[0][3] = origin.x;
			world.m[1][3] = origin.y;
			world.m[2][3] = origin.z;
			return world;
		}

		/// The game's, as vphysics' own are only springs' ends from the game: a client's object's world points are relative
		/// to the client frame
		void LocalToWorldHook(void* object, float* world, const float* local)
		{
			auto& state = Current();
			auto frame = ClientObjectFrame(object);
			if (!frame || !DoublePhysicsObjects() || !world || !local)
				return state.originalLocalToWorld(object, world, local);
			auto relative = mirror::Narrow(math::VectorTransform(math::Vector3d(FloatsAt(local)), WorldMatrix(state, object)) - *frame);
			world[0] = relative.x;
			world[1] = relative.y;
			world[2] = relative.z;
		}

		void WorldToLocalHook(void* object, float* local, const float* world)
		{
			auto& state = Current();
			auto frame = ClientObjectFrame(object);
			if (!frame || !DoublePhysicsObjects() || !world || !local)
				return state.originalWorldToLocal(object, local, world);
			auto in = math::VectorITransform(*frame + math::Vector3d(FloatsAt(world)), WorldMatrix(state, object)).ToFloat();
			local[0] = in.x;
			local[1] = in.y;
			local[2] = in.z;
		}

		/// Whether its first call is GetPositionMatrix through the vtable (call [rax + slot * 8]), as LocalToWorld's and
		/// WorldToLocal's are
		bool CallsPositionMatrix(std::uintptr_t function, int positionMatrixSlot)
		{
			constexpr std::size_t Reach = 0x30;
			for (std::size_t at = 0; at + 6 <= Reach; ++at)
			{
				auto code = function + at;
				if (ReadAt<std::uint8_t>(code) == 0xFF && ReadAt<std::uint8_t>(code + 1) == 0x90)
					return ReadAt<std::int32_t>(code + 2) == positionMatrixSlot * 8;
			}
			return false;
		}

		/// Whether it loads metres to inches from a constant, as GetContactPoint does
		bool ScalesToInches(std::uintptr_t function)
		{
			constexpr std::size_t Reach = 0x40;
			for (std::size_t at = 0; at + 8 <= Reach; ++at)
			{
				auto code = function + at;
				if (ReadAt<std::uint8_t>(code) != 0xF3 || ReadAt<std::uint8_t>(code + 1) != 0x0F || ReadAt<std::uint8_t>(code + 2) != 0x10
					|| (ReadAt<std::uint8_t>(code + 3) & 0xC7) != 0x05)
					continue;
				return ReadAt<float>(code + 8 + ReadAt<std::int32_t>(code + 4)) == static_cast<float>(1.0 / 0.0254);
			}
			return false;
		}
#endif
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
		auto velocityAtPointSlot = sites::GetVelocityAtPointSlot.Get();
		auto applyForceOffsetSlot = sites::ApplyForceOffsetSlot.Get();
		auto forceOffsetSlot = sites::CalculateForceOffsetSlot.Get();
		auto velocityOffsetSlot = sites::CalculateVelocityOffsetSlot.Get();
		auto shadowPositionSlot = sites::GetShadowPositionSlot.Get();
		for (const auto* slot : {&velocityAtPointSlot, &applyForceOffsetSlot, &forceOffsetSlot, &velocityOffsetSlot, &shadowPositionSlot})
		{
			if (!*slot)
				return std::unexpected(slot->error());
		}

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
		auto shadowPosition = binary->objectVTable[*shadowPositionSlot];
		if (auto found = sites::GetShadowPosition.ResolveAt(shadowPosition); !found)
			return std::unexpected(found.error());
		auto shadowDetour = Detour::Create(reinterpret_cast<void*>(shadowPosition), reinterpret_cast<void*>(&GetShadowPositionHook));
		if (!shadowDetour)
			return std::unexpected(shadowDetour.error());
		state.originalShadowPosition = shadowDetour->Original<GetShadowPositionFn>();
		if (auto enabled = shadowDetour->Enable(); !enabled)
			return enabled;
		state.pointDetours.push_back(std::move(*shadowDetour));

#if defined(_WIN32)
		// only the game's own client has objects of its own
		auto contactPointSlot = sites::GetContactPointSlot.Get();
		if (!contactPointSlot)
			return std::unexpected(contactPointSlot.error());
		auto contactPoint = binary->objectVTable[*contactPointSlot];
		if (!ScalesToInches(contactPoint))
			return std::unexpected(std::format("IPhysicsObject slot {} doesn't look like GetContactPoint", *contactPointSlot));
		auto contactDetour = Detour::Create(reinterpret_cast<void*>(contactPoint), reinterpret_cast<void*>(&GetContactPointHook));
		if (!contactDetour)
			return std::unexpected(contactDetour.error());
		state.originalContactPoint = contactDetour->Original<GetContactPointFn>();
		if (auto enabled = contactDetour->Enable(); !enabled)
			return enabled;
		state.pointDetours.push_back(std::move(*contactDetour));

		int positionMatrixSlot = -1;
		for (int slot = 0; slot < 128 && positionMatrixSlot < 0; ++slot)
		{
			if (binary->objectVTable[slot] == reinterpret_cast<std::uintptr_t>(binary->getPositionMatrix))
				positionMatrixSlot = slot;
		}
		auto localToWorldSlot = sites::LocalToWorldSlot.Get();
		auto worldToLocalSlot = sites::WorldToLocalSlot.Get();
		if (!localToWorldSlot || !worldToLocalSlot)
			return std::unexpected(!localToWorldSlot ? localToWorldSlot.error() : worldToLocalSlot.error());
		for (auto [slot, hook, original] : {std::tuple{*localToWorldSlot, &LocalToWorldHook, &state.originalLocalToWorld},
				 std::tuple{*worldToLocalSlot, &WorldToLocalHook, &state.originalWorldToLocal}})
		{
			auto function = binary->objectVTable[slot];
			if (!CallsPositionMatrix(function, positionMatrixSlot))
				return std::unexpected(std::format("IPhysicsObject slot {} doesn't look like LocalToWorld or WorldToLocal", slot));
			auto made = Detour::Create(reinterpret_cast<void*>(function), reinterpret_cast<void*>(hook));
			if (!made)
				return std::unexpected(made.error());
			*original = made->Original<LocalToWorldFn>();
			if (auto enabled = made->Enable(); !enabled)
				return enabled;
			state.pointDetours.push_back(std::move(*made));
		}
		auto createSnapshotSlot = sites::CreateFrictionSnapshotSlot.Get();
		if (!createSnapshotSlot)
			return std::unexpected(createSnapshotSlot.error());
		state.snapshotVTable = SnapshotVTable(binary->objectVTable[*createSnapshotSlot]);
		if (!state.snapshotVTable || !ScalesToInches(state.snapshotVTable[SnapshotPointSlot]))
			return std::unexpected("CreateFrictionSnapshot doesn't make a snapshot GMX knows");
		auto snapshotDetour =
			Detour::Create(reinterpret_cast<void*>(state.snapshotVTable[SnapshotPointSlot]), reinterpret_cast<void*>(&SnapshotPointHook));
		if (!snapshotDetour)
			return std::unexpected(snapshotDetour.error());
		state.originalSnapshotPoint = snapshotDetour->Original<SnapshotPointFn>();
		if (auto enabled = snapshotDetour->Enable(); !enabled)
			return enabled;
		state.pointDetours.push_back(std::move(*snapshotDetour));
		SetVPhysicsCode(image.code);
#endif

		for (auto hooked : {
				 pointHook(*velocityAtPointSlot, &GetVelocityAtPointHook, state.originalVelocityAtPoint),
				 pointHook(*applyForceOffsetSlot, &ApplyForceOffsetHook, state.originalApplyForceOffset),
				 pointHook(*forceOffsetSlot, &CalculateForceOffsetHook, state.originalForceOffset),
				 pointHook(*velocityOffsetSlot, &CalculateVelocityOffsetHook, state.originalVelocityOffset),
			 })
		{
			if (!hooked)
				return hooked;
		}
		return {};
	}
}
