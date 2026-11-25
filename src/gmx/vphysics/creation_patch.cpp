#include "gmx/vphysics/creation_patch.h"

#include "gmx/vphysics/vphysics_binary.h"

#include "gmx/hooking/detour.h"
#include "gmx/memory/code.h"
#include "gmx/memory/signature.h"

#include <atomic>
#include <format>
#include <optional>
#include <vector>

namespace gmx::vphysics
{
	namespace
	{
		// sub_18001B340 and sub_18001B6F0 in 2026.09.17
		constexpr const char* CreatePolyPattern =
			"48 89 5C 24 08 48 89 6C 24 10 56 57 41 55 41 56 41 57 48 81 EC B0 01 00 00 48 8B B4 24 ?? ?? ?? ?? "
			"49 8B D9 41 8B E8 4C 8B FA 4C 8B E9 45 85 C0";
		constexpr const char* CreateSpherePattern =
			"48 8B C4 48 89 58 08 48 89 68 18 48 89 70 20 57 48 81 EC 40 01 00 00 0F 29 70 E8 48 8D 54 24 60 48 8B F9";

		// objectparams_t::pGameData
		constexpr std::ptrdiff_t ParamsGameData = 0x28;

		using CreatePolyFn = GamePhysicsObject* (*)(void* environment, void* collide, int material, const float* position,
			const float* angles, const std::byte* params, std::uint8_t isStatic);
		using DeleteFn = void* (*)(GamePhysicsObject* object, unsigned flags);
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
		};

		State& Current()
		{
			static State state;
			return state;
		}

		void* DeleteHook(GamePhysicsObject* object, unsigned flags)
		{
			auto& state = Current();
			if (auto destroyed = state.destroyed.load())
				destroyed(object);
			return state.originalDelete(object, flags);
		}

		GamePhysicsObject* Created(GamePhysicsObject* object, const std::byte* params)
		{
			auto handler = Current().handler.load();
			if (object && params && handler)
				handler(object, ReadAt<void*>(reinterpret_cast<std::uintptr_t>(params + ParamsGameData)));
			return object;
		}

		GamePhysicsObject* CreatePolyHook(void* environment, void* collide, int material, const float* position,
			const float* angles, const std::byte* params, std::uint8_t isStatic)
		{
			return Created(Current().originalPoly(environment, collide, material, position, angles, params, isStatic), params);
		}

		GamePhysicsObject* CreateSphereHook(void* environment, float radius, int material, const float* position,
			const float* angles, const std::byte* params, std::uint8_t isStatic)
		{
			return Created(Current().originalSphere(environment, radius, material, position, angles, params, isStatic), params);
		}

		std::expected<std::uintptr_t, std::string> FindUnique(const ModuleImage& image, const char* pattern, const char* what)
		{
			auto signature = Signature::Parse(pattern);
			if (!signature)
				return std::unexpected(std::format("{}: {}", what, signature.error()));
			auto offset = signature->FindUnique(image.code);
			if (!offset)
				return std::unexpected(std::format("{}: {}", what, offset.error()));
			return reinterpret_cast<std::uintptr_t>(image.code.data()) + *offset;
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
		auto poly = FindUnique(image, CreatePolyPattern, "CreatePhysicsObject");
		if (!poly)
			return std::unexpected(poly.error());
		auto sphere = FindUnique(image, CreateSpherePattern, "CreatePhysicsSphere");
		if (!sphere)
			return std::unexpected(sphere.error());
		return CreationSites{.createPolyObject = *poly, .createSphereObject = *sphere};
	}

	std::expected<void, std::string> CreationPatch::Apply(const ModuleImage& image)
	{
		auto sites = CreationSites::Locate(image);
		if (!sites)
			return std::unexpected(sites.error());

		auto binary = VPhysicsBinary::Find(image);
		if (!binary)
			return std::unexpected(binary.error());

		auto& state = Current();
		for (auto hooked : {
				 Hook(state, sites->createPolyObject, &CreatePolyHook, state.originalPoly),
				 Hook(state, sites->createSphereObject, &CreateSphereHook, state.originalSphere),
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
