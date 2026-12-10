#pragma once

#include "gmx/patching/site.h"

// vphysics' interface slots GMX calls through (static_objects.h). IPhysics has no virtual destructor; the others start
// with one, which takes two slots under the Itanium ABI

namespace gmx::vphysics::sites
{
	inline constexpr Value<int> GetActiveEnvironmentByIndexSlot = Value<int>("IPhysics::GetActiveEnvironmentByIndex slot").With(Windows64, 7).With(LinuxDev64, 7);
	inline constexpr Value<int> CreatePolyObjectStaticSlot = Value<int>("IPhysicsEnvironment::CreatePolyObjectStatic slot").With(Windows64, 8).With(LinuxDev64, 9);
	inline constexpr Value<int> DestroyObjectSlot = Value<int>("IPhysicsEnvironment::DestroyObject slot").With(Windows64, 10).With(LinuxDev64, 11);
	inline constexpr Value<int> CreateFluidControllerSlot = Value<int>("IPhysicsEnvironment::CreateFluidController slot").With(Windows64, 11).With(LinuxDev64, 12);
	inline constexpr Value<int> DestroyFluidControllerSlot = Value<int>("IPhysicsEnvironment::DestroyFluidController slot").With(Windows64, 12).With(LinuxDev64, 13);
	inline constexpr Value<int> SimulateSlot = Value<int>("IPhysicsEnvironment::Simulate slot").With(Windows64, 34).With(LinuxDev64, 35);
	inline constexpr Value<int> GetActiveObjectCountSlot =
		Value<int>("IPhysicsEnvironment::GetActiveObjectCount slot").With(Windows64, 45).With(LinuxDev64, 46);
	inline constexpr Value<int> GetActiveObjectsSlot = Value<int>("IPhysicsEnvironment::GetActiveObjects slot").With(Windows64, 46).With(LinuxDev64, 47);
	inline constexpr Value<int> GetObjectListSlot = Value<int>("IPhysicsEnvironment::GetObjectList slot").With(Windows64, 47).With(LinuxDev64, 48);
	inline constexpr Value<int> DestroyCollideSlot = Value<int>("IPhysicsCollision::DestroyCollide slot").With(Windows64, 16).With(LinuxDev64, 17);
	inline constexpr Value<int> BBoxToCollideSlot = Value<int>("IPhysicsCollision::BBoxToCollide slot").With(Windows64, 29).With(LinuxDev64, 30);
	inline constexpr Value<int> KeyParserCreateSlot = Value<int>("IPhysicsCollision::VPhysicsKeyParserCreate slot").With(Windows64, 38).With(LinuxDev64, 39);
	inline constexpr Value<int> KeyParserDestroySlot = Value<int>("IPhysicsCollision::VPhysicsKeyParserDestroy slot").With(Windows64, 39).With(LinuxDev64, 40);
	inline constexpr Value<int> GetSurfaceIndexSlot = Value<int>("IPhysicsSurfaceProps::GetSurfaceIndex slot").With(Windows64, 3).With(LinuxDev64, 4);
	inline constexpr Value<int> IsStaticSlot = Value<int>("IPhysicsObject::IsStatic slot").With(Windows64, 1).With(LinuxDev64, 2);
	inline constexpr Value<int> IsAsleepSlot = Value<int>("IPhysicsObject::IsAsleep slot").With(Windows64, 2).With(LinuxDev64, 3);
	inline constexpr Value<int> SleepSlot = Value<int>("IPhysicsObject::Sleep slot").With(Windows64, 25).With(LinuxDev64, 26);
	inline constexpr Value<int> GetGameDataSlot = Value<int>("IPhysicsObject::GetGameData slot").With(Windows64, 17).With(LinuxDev64, 18);
	inline constexpr Value<int> SetCallbackFlagsSlot = Value<int>("IPhysicsObject::SetCallbackFlags slot").With(Windows64, 22).With(LinuxDev64, 23);
	inline constexpr Value<int> GetCallbackFlagsSlot = Value<int>("IPhysicsObject::GetCallbackFlags slot").With(Windows64, 23).With(LinuxDev64, 24);
	inline constexpr Value<int> SetContentsSlot = Value<int>("IPhysicsObject::SetContents slot").With(Windows64, 41).With(LinuxDev64, 42);
}
