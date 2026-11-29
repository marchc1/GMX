#pragma once

#include <string_view>

// Static physics objects GMX adds to a physics environment beside the map's: through vphysics' own interfaces

namespace gmx::vphysics
{
	// IPhysics (after IAppSystem's 5), IPhysicsEnvironment, IPhysicsCollision, IPhysicsSurfaceProps, IPhysicsObject
	inline constexpr int GetActiveEnvironmentByIndexSlot = 7;
	inline constexpr int CreatePolyObjectStaticSlot = 8;
	inline constexpr int DestroyObjectSlot = 10;
	inline constexpr int CreateFluidControllerSlot = 11;
	inline constexpr int DestroyFluidControllerSlot = 12;
	inline constexpr int GetObjectListSlot = 47;
	inline constexpr int DestroyCollideSlot = 16;
	inline constexpr int BBoxToCollideSlot = 29;
	inline constexpr int KeyParserCreateSlot = 38;
	inline constexpr int KeyParserDestroySlot = 39;
	inline constexpr int GetSurfaceIndexSlot = 3;
	inline constexpr int IsStaticSlot = 1;
	inline constexpr int GetGameDataSlot = 17;
	inline constexpr int SetCallbackFlagsSlot = 22;
	inline constexpr int GetCallbackFlagsSlot = 23;
	inline constexpr int SetContentsSlot = 41;
	/// CALLBACK_FLUID_TOUCH, which PhysCreateWorld_Shared sets on every world object
	inline constexpr unsigned short FluidTouchCallback = 0x200;

	struct Vector3f
	{
		float x, y, z;
	};

	/// objectparams_t
	struct ObjectParams
	{
		Vector3f* massCenterOverride = nullptr;
		float mass = 1.0f;
		float inertia = 1.0f;
		float damping = 0.0f;
		float rotDamping = 0.0f;
		float rotInertiaLimit = 0.0f;
		const char* name = "gmx";
		void* gameData = nullptr;
		float volume = 0.0f;
		float dragCoefficient = 1.0f;
		bool enableCollisions = true;
	};

	using CreatePolyObjectFn = void* (*)(void* environment, const void* collide, int material, const Vector3f* position,
		const Vector3f* angles, ObjectParams* params);
	using DestroyObjectFn = void (*)(void* environment, void* object);
	using GetEnvironmentFn = void* (*)(void* physics, int index);
	using GetObjectListFn = void* const* (*)(const void* environment, int* count);
	using GetSurfaceIndexFn = int (*)(const void* props, const char* name);
	using IsStaticFn = bool (*)(const void* object);
	using GetGameDataFn = void* (*)(const void* object);

	template <class Fn>
	Fn Virtual(const void* object, int slot)
	{
		return reinterpret_cast<Fn>((*static_cast<void* const* const*>(object))[slot]);
	}

	/// vphysics' IPhysics, IPhysicsCollision and IPhysicsSurfaceProps
	struct Interfaces
	{
		void* physics = nullptr;
		void* collision = nullptr;
		void* surfaceProps = nullptr;
	};

	/// Null members until vphysics.dll is loaded
	const Interfaces& PhysicsInterfaces();

	/// The map's world entity, the game data of its static objects: CWorld on a server, C_World on a client
	void* FindWorldEntity(void* const* objects, int count);
}
