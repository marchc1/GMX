#pragma once

#include <string_view>

// Static physics objects GMX adds to a physics environment beside the map's: through vphysics' own interfaces

namespace gmx::vphysics
{
	/// vphysics' interface slots (interface_sites.h): IPhysics, IPhysicsEnvironment, IPhysicsCollision,
	/// IPhysicsSurfaceProps, IPhysicsObject
	struct InterfaceSlots
	{
		int getActiveEnvironmentByIndex = 0;
		int createPolyObjectStatic = 0;
		int destroyObject = 0;
		int createFluidController = 0;
		int destroyFluidController = 0;
		int simulate = 0;
		int getActiveObjectCount = 0;
		int getActiveObjects = 0;
		int getObjectList = 0;
		int destroyCollide = 0;
		int bBoxToCollide = 0;
		int keyParserCreate = 0;
		int keyParserDestroy = 0;
		int getSurfaceIndex = 0;
		int isStatic = 0;
		int isAsleep = 0;
		int sleep = 0;
		int getGameData = 0;
		int setCallbackFlags = 0;
		int getCallbackFlags = 0;
		int setContents = 0;
	};

	/// This build's slots, read once. GMX can't run without them, so a build without them is fatal
	const InterfaceSlots& PhysicsSlots();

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
	using GetActiveObjectCountFn = int (*)(const void* environment);
	using GetActiveObjectsFn = void (*)(const void* environment, void** objects);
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
