#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// vphysics.dll's interface slots and layouts for a GMX map's physics (level_physics.h)

namespace gmx::vphysics::sites
{
	// IPhysicsCollision. Linux: its destructor takes slots 0 and 1, the TraceBox overloads are in declaration order
	/// ConvexFromVerts(Vector** points, int count)
	inline constexpr Value<int> ConvexFromVertsSlot = Value<int>("IPhysicsCollision::ConvexFromVerts slot").With(Windows64, 1).With(LinuxDev64, 2);
	inline constexpr Value<int> PolysoupCreateSlot = Value<int>("IPhysicsCollision::PolysoupCreate slot").With(Windows64, 10).With(LinuxDev64, 11);
	inline constexpr Value<int> PolysoupDestroySlot = Value<int>("IPhysicsCollision::PolysoupDestroy slot").With(Windows64, 11).With(LinuxDev64, 12);
	inline constexpr Value<int> PolysoupAddTriangleSlot =
		Value<int>("IPhysicsCollision::PolysoupAddTriangle slot").With(Windows64, 12).With(LinuxDev64, 13);
	inline constexpr Value<int> ConvertPolysoupToCollideSlot =
		Value<int>("IPhysicsCollision::ConvertPolysoupToCollide slot").With(Windows64, 13).With(LinuxDev64, 14);
	inline constexpr Value<int> ConvertConvexToCollideSlot =
		Value<int>("IPhysicsCollision::ConvertConvexToCollide slot").With(Windows64, 14).With(LinuxDev64, 15);
	/// TraceBox(const Ray_t&, const CPhysCollide*, const Vector& origin, const QAngle& angles, trace_t*): the overload
	/// that passes a mask of -1 on to slot 31 (vphysics.dll 0x18000a3d0 in 2026.12.03)
	inline constexpr Value<int> TraceBoxSlot = Value<int>("IPhysicsCollision::TraceBox slot").With(Windows64, 32).With(LinuxDev64, 33);
	/// VCollideLoad(vcollide_t*, int solidCount, const char* buffer, int size, bool swap) and VCollideUnload
	inline constexpr Value<int> VCollideLoadSlot = Value<int>("IPhysicsCollision::VCollideLoad slot").With(Windows64, 36).With(LinuxDev64, 37);
	inline constexpr Value<int> VCollideUnloadSlot = Value<int>("IPhysicsCollision::VCollideUnload slot").With(Windows64, 37).With(LinuxDev64, 38);
	// vcollide_t: solid count (15 bits), solids, key values
	inline constexpr Value<std::ptrdiff_t> CollideSolids = Value<std::ptrdiff_t>("vcollide_t::solids").With(Windows64, 0x8).With(LinuxDev64, 0x8);
	inline constexpr Value<std::ptrdiff_t> CollideKeyValues = Value<std::ptrdiff_t>("vcollide_t::pKeyValues").With(Windows64, 0x10).With(LinuxDev64, 0x10);
	// IPhysicsEnvironment
	inline constexpr Value<int> IsCollisionModelUsedSlot =
		Value<int>("IPhysicsEnvironment::IsCollisionModelUsed slot").With(Windows64, 55).With(LinuxDev64, 56);
	/// CPhysicsEnvironment::DestroyObject (vphysics.dll 0x180013250 in 2026.12.03) marks an object made since the last step
	/// to be deleted silently, without waking what touches it: or byte ptr [object + flags], bit. Read from its code
	inline constexpr Site SilentDelete = Site("CPhysicsObject's silent delete flag")
		.WithSignature(Windows64, "66 09 43 ?? 45 3B 81 ?? ?? ?? ?? 7E 04 80 4B {flags:i8} {bit:u8}");
	// IVPhysicsKeyParser (Linux: two destructor slots)
	inline constexpr Value<int> BlockNameSlot = Value<int>("IVPhysicsKeyParser::GetCurrentBlockName slot").With(Windows64, 1).With(LinuxDev64, 2);
	inline constexpr Value<int> FinishedSlot = Value<int>("IVPhysicsKeyParser::Finished slot").With(Windows64, 2).With(LinuxDev64, 3);
	inline constexpr Value<int> ParseFluidSlot = Value<int>("IVPhysicsKeyParser::ParseFluid slot").With(Windows64, 4).With(LinuxDev64, 5);
	inline constexpr Value<int> SkipBlockSlot = Value<int>("IVPhysicsKeyParser::SkipBlock slot").With(Windows64, 9).With(LinuxDev64, 10);
	/// fluid_t's fluidparams_t, from its surface plane on (fluid_t's size is FluidSize in level_physics.cpp)
	inline constexpr Value<std::ptrdiff_t> FluidParams = Value<std::ptrdiff_t>("fluid_t::params").With(Windows64, 0x208).With(LinuxDev64, 0x208);
}
