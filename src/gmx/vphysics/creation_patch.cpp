#include "gmx/vphysics/creation_patch.h"

#include "gmx/vphysics/client_world.h"
#include "gmx/vphysics/creation_sites.h"
#include "gmx/vphysics/physics_object_double.h"
#include "gmx/vphysics/vphysics_patch.h"
#include "gmx/vphysics/vphysics_binary.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"

#include <atomic>
#include <format>
#include <optional>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		using CreatePolyFn = GamePhysicsObject* (*)(void* environment, void* collide, int material, const float* position,
			const float* angles, const std::byte* params, std::uint8_t isStatic);
#if defined(_WIN32)
		/// CPhysicsObject's vtable slot 0: MSVC's deleting destructor
		using DeleteFn = void* (*)(GamePhysicsObject* object, unsigned flags);
#else
		/// CPhysicsObject's vtable slot 0: the complete object destructor, which the deleting one (slot 1) calls
		using DeleteFn = void (*)(GamePhysicsObject* object);
#endif
		using CreateSphereFn = GamePhysicsObject* (*)(void* environment, float radius, int material, const float* position,
			const float* angles, const std::byte* params, std::uint8_t isStatic);

		struct State
		{
			std::vector<Detour> detours;
			CreatePolyFn originalPoly = nullptr;
			CreateSphereFn originalSphere = nullptr;
			DeleteFn originalDelete = nullptr;
			std::atomic<ObjectCreatedHandler> handler = nullptr;
			std::atomic<ObjectDestroyedHandler> destroyed = nullptr;
			/// sites::ParamsGameData
			std::ptrdiff_t paramsGameData = 0;
		};

		State& Current()
		{
			static State state;
			return state;
		}

#if defined(_WIN32)
		void* DeleteHook(GamePhysicsObject* object, unsigned flags)
		{
			auto& state = Current();
			NoteObjectDestroyed(object);
			if (auto destroyed = state.destroyed.load())
				destroyed(object);
			return state.originalDelete(object, flags);
		}
#else
		void DeleteHook(GamePhysicsObject* object)
		{
			auto& state = Current();
			NoteObjectDestroyed(object);
			if (auto destroyed = state.destroyed.load())
				destroyed(object);
			state.originalDelete(object);
		}
#endif

		/// Where in the world an object the client's code makes goes: its position is relative to the client frame
		std::optional<math::Vector3d> ClientPlace(void* environment, const float* position)
		{
			if (!position || !IsClientEnvironment(environment) || InWorldPlacement())
				return std::nullopt;
			auto frame = ClientWorldFrame();
			if (!frame)
				return std::nullopt;
			return *frame + math::Vector3d{position[0], position[1], position[2]};
		}

		/// Made at the float nearest the place, then put on it exactly
		template <class Make>
		GamePhysicsObject* MakeAt(const std::optional<math::Vector3d>& place, const float* position, const float* angles, Make make)
		{
			if (!place)
				return make(position);
			auto near = place->ToFloat();
			const float floats[3] = {near.x, near.y, near.z};
			auto* object = make(floats);
			auto objects = DoublePhysicsObjects();
			if (object && objects && math::Vector3d(near) != *place)
			{
				math::Angle turned = angles ? math::Angle{angles[0], angles[1], angles[2]} : math::Angle{};
				objects->SetPosition(object, *place, turned, true);
			}
			return object;
		}

		GamePhysicsObject* Created(void* environment, GamePhysicsObject* object, const std::byte* params)
		{
			auto& state = Current();
			NoteObjectCreated(environment, object);
			auto handler = state.handler.load();
			if (object && params && handler)
				handler(object, ReadAt<void*>(reinterpret_cast<std::uintptr_t>(params + state.paramsGameData)));
			return object;
		}

		GamePhysicsObject* CreatePolyHook(void* environment, void* collide, int material, const float* position,
			const float* angles, const std::byte* params, std::uint8_t isStatic)
		{
			auto* object = MakeAt(ClientPlace(environment, position), position, angles, [&](const float* at) {
				return Current().originalPoly(environment, collide, material, at, angles, params, isStatic);
			});
			return Created(environment, object, params);
		}

		GamePhysicsObject* CreateSphereHook(void* environment, float radius, int material, const float* position,
			const float* angles, const std::byte* params, std::uint8_t isStatic)
		{
			auto* object = MakeAt(ClientPlace(environment, position), position, angles, [&](const float* at) {
				return Current().originalSphere(environment, radius, material, at, angles, params, isStatic);
			});
			return Created(environment, object, params);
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

	void SetObjectCreatedHandler(ObjectCreatedHandler handler)
	{
		Current().handler = handler;
	}

	void SetObjectDestroyedHandler(ObjectDestroyedHandler handler)
	{
		Current().destroyed = handler;
	}

	std::expected<CreationSites, std::string> CreationSites::Locate(const ModuleImage& image)
	{
		auto poly = sites::CreatePhysicsObject.Resolve(image);
		if (!poly)
			return std::unexpected(poly.error());
		auto sphere = sites::CreatePhysicsSphere.Resolve(image);
		if (!sphere)
			return std::unexpected(sphere.error());
		return CreationSites{.createPolyObject = poly->Address(), .createSphereObject = sphere->Address()};
	}

	std::expected<void, std::string> CreationPatch::Apply(const ModuleImage& image)
	{
		auto found = CreationSites::Locate(image);
		if (!found)
			return std::unexpected(found.error());

		auto binary = VPhysicsBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());
		auto paramsGameData = sites::ParamsGameData.Get();
		if (!paramsGameData)
			return std::unexpected(paramsGameData.error());

		auto& state = Current();
		state.paramsGameData = *paramsGameData;
		for (auto hooked : {
				 Hook(state, found->createPolyObject, &CreatePolyHook, state.originalPoly),
				 Hook(state, found->createSphereObject, &CreateSphereHook, state.originalSphere),
				 Hook(state, binary->objectVTable[0], &DeleteHook, state.originalDelete),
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
		return {};
	}
}
