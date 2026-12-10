#pragma once

#include "gmx/patching/site.h"

// vphysics.dll's sites for the position patch (position_patch.h)

namespace gmx::vphysics::sites
{
	// IPhysicsObject's calls taking a world point
	inline constexpr Value<int> GetVelocityAtPointSlot = Value<int>("IPhysicsObject::GetVelocityAtPoint slot").With(Windows64, 53).With(LinuxDev64, 54);
	inline constexpr Value<int> ApplyForceOffsetSlot = Value<int>("IPhysicsObject::ApplyForceOffset slot").With(Windows64, 60).With(LinuxDev64, 61);
	inline constexpr Value<int> CalculateForceOffsetSlot = Value<int>("IPhysicsObject::CalculateForceOffset slot").With(Windows64, 62).With(LinuxDev64, 63);
	inline constexpr Value<int> CalculateVelocityOffsetSlot =
		Value<int>("IPhysicsObject::CalculateVelocityOffset slot").With(Windows64, 63).With(LinuxDev64, 64);

	/// LocalToWorld and WorldToLocal: through GetPositionMatrix (0x18001cd60 and 0x18001e3e0 in 2026.12.03)
	inline constexpr Value<int> LocalToWorldSlot = Value<int>("IPhysicsObject::LocalToWorld slot").With(Windows64, 55);
	inline constexpr Value<int> WorldToLocalSlot = Value<int>("IPhysicsObject::WorldToLocal slot").With(Windows64, 56);

	/// CreateFrictionSnapshot: its maker loads CPhysicsFrictionSnapshot's vtable (0x18001b180 in 2026.12.03)
	inline constexpr Value<int> CreateFrictionSnapshotSlot = Value<int>("IPhysicsObject::CreateFrictionSnapshot slot").With(Windows64, 79);

	/// GetContactPoint: a contact's point, from IVP's floats scaled to inches (0x18001bb80 in 2026.12.03)
	inline constexpr Value<int> GetContactPointSlot = Value<int>("IPhysicsObject::GetContactPoint slot").With(Windows64, 66);

	/// GetShadowPosition: where the object will be at the next PSI, from its core
	inline constexpr Value<int> GetShadowPositionSlot = Value<int>("IPhysicsObject::GetShadowPosition slot").With(Windows64, 69).With(LinuxDev64, 70);
	inline constexpr Site GetShadowPosition = Site("IPhysicsObject::GetShadowPosition")
		.WithSignature(Windows64, "48 89 5C 24 08 57 48 81 EC A0 00 00 00 48 8B 49 10 48 8B DA 49 8B F8")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 55 41 54 4C 8D AD 60 FF FF FF 49 89 D4 53 48 89 F3 4C 89 EE 48 81 EC 88 00 00 00 48 8B 7F 10 48 8B 47 30 F2 0F 10 80");
}
