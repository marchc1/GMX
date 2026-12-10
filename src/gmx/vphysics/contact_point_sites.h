#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// vphysics.dll's sites for the far contact points patch (contact_point_patch.h)

namespace gmx::vphysics::sites
{
	/// CPhysicsCollisionData::GetContactPoint: ConvertPositionToHL(event->contact_point_ws) through float 39.37
	inline constexpr Site GetContactPoint = Site("CPhysicsCollisionData::GetContactPoint")
		.WithSignature(Windows64,
			"F3 0F 10 0D ?? ?? ?? ?? 48 8B 41 08 0F 5A C9 0F 28 C1 F2 0F 59 48 08 F2 0F 59 40 10 66 0F 5A D0 66 0F 5A C1 "
			"F3 0F 11 52 04")
		// Linux: the scale is g_PhysicsUnits.unitScaleMetersInv
		.WithSignature(LinuxDev64,
			"48 8B 47 08 66 0F EF C0 48 8D 15 ?? ?? ?? ?? F2 0F 10 48 10 F3 0F 5A 42 04 F2 0F 59 C8 F2 0F 59 40 08 F2 0F 5A C9 F3 0F 11 4E 04");
	/// its event, starting with the contact point
	inline constexpr Value<std::ptrdiff_t> CollisionDataEvent =
		Value<std::ptrdiff_t>("CPhysicsCollisionData event").With(Windows64, 0x8).With(LinuxDev64, 0x8);
}
