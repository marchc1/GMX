#include "gmx/vphysics/client_world.h"

#include "gmx/engine/double_queries.h"
#include "gmx/vphysics/static_objects.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <shared_mutex>
#include <unordered_set>

namespace gmx::vphysics
{
	namespace
	{
		struct State
		{
			std::shared_mutex mutex;
			std::atomic<void*> environment = nullptr;
			std::unordered_set<const void*> objects;
			std::atomic<std::uintptr_t> codeBegin = 0;
			std::atomic<std::uintptr_t> codeEnd = 0;
		};

		State& Current()
		{
			static State state;
			return state;
		}

		thread_local bool worldPlacement = false;

		bool AtOrigin(const math::Vector3d& frame)
		{
			return frame.x == 0.0 && frame.y == 0.0 && frame.z == 0.0;
		}
	}

	void TrackClientEnvironment(void* environment)
	{
		auto& state = Current();
		std::unique_lock lock(state.mutex);
		state.objects.clear();
		state.environment = environment;
		if (!environment)
			return;
		int count = 0;
		auto* const* objects = Virtual<GetObjectListFn>(environment, PhysicsSlots().getObjectList)(environment, &count);
		for (int i = 0; objects && i < count; ++i)
			state.objects.insert(objects[i]);
	}

	void NoteObjectCreated(void* environment, const void* object)
	{
		auto& state = Current();
		if (!object || !environment || environment != state.environment.load(std::memory_order_relaxed))
			return;
		std::unique_lock lock(state.mutex);
		state.objects.insert(object);
	}

	void NoteObjectDestroyed(const void* object)
	{
		auto& state = Current();
		if (!state.environment.load(std::memory_order_relaxed))
			return;
		std::unique_lock lock(state.mutex);
		state.objects.erase(object);
	}

	bool IsClientEnvironment(const void* environment)
	{
		return environment && environment == Current().environment.load(std::memory_order_relaxed);
	}

	bool IsClientObject(const void* object)
	{
		auto& state = Current();
		if (!state.environment.load(std::memory_order_relaxed))
			return false;
		std::shared_lock lock(state.mutex);
		return state.objects.contains(object);
	}

	std::optional<math::Vector3d> ClientWorldFrame()
	{
		if (!Current().environment.load(std::memory_order_relaxed))
			return std::nullopt;
		auto frame = engine::ClientFrame();
		if (!frame || AtOrigin(*frame))
			return std::nullopt;
		return frame;
	}

	void SetVPhysicsCode(std::span<const std::byte> code)
	{
		auto& state = Current();
		state.codeBegin = reinterpret_cast<std::uintptr_t>(code.data());
		state.codeEnd = reinterpret_cast<std::uintptr_t>(code.data() + code.size());
	}

	bool FromVPhysics(const void* caller)
	{
		const auto& state = Current();
		auto at = reinterpret_cast<std::uintptr_t>(caller);
		return at && at >= state.codeBegin.load(std::memory_order_relaxed) && at < state.codeEnd.load(std::memory_order_relaxed);
	}

	std::optional<math::Vector3d> ClientObjectFrame(const void* object, const void* caller)
	{
		auto frame = ClientWorldFrame();
		if (!frame)
			return std::nullopt;
		if (FromVPhysics(caller))
			return std::nullopt;
		auto& state = Current();
		std::shared_lock lock(state.mutex);
		if (!state.objects.contains(object))
			return std::nullopt;
		return frame;
	}

	WorldPlacement::WorldPlacement() : outer_(worldPlacement)
	{
		worldPlacement = true;
	}

	WorldPlacement::~WorldPlacement()
	{
		worldPlacement = outer_;
	}

	bool InWorldPlacement()
	{
		return worldPlacement;
	}
}
