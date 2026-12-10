#pragma once

#include "gmx/patching/site.h"

#include <cstdint>

// server.dll's sites for the constraint sources patch (constraint_sources_patch.h)

namespace gmx::server::sites
{
	/// After CBaseEntity's 245 slots and CPhysConstraint's two (246 and two on Linux: the destructor takes two)
	inline constexpr Value<int> CreateConstraintSlot = Value<int>("CPhysConstraint::CreateConstraint slot").With(Windows64, 247).With(LinuxDev64, 248);
	inline constexpr Value<int> ActivateSlot = Value<int>("CBaseEntity::Activate slot").With(Windows64, 33).With(LinuxDev64, 34);

	// IPhysicsEnvironment slots, in bytes into the vtable, MSVC order: the symbolled Linux vphysics less its second
	// destructor. On Linux, with it: 8 more
	inline constexpr Value<std::int32_t> CreateSpring =
		Value<std::int32_t>("IPhysicsEnvironment::CreateSpring slot").With(Windows64, 0x68).With(LinuxDev64, 0x70);
	inline constexpr Value<std::int32_t> CreateRagdollConstraint =
		Value<std::int32_t>("IPhysicsEnvironment::CreateRagdollConstraint slot").With(Windows64, 0x78).With(LinuxDev64, 0x80);
	inline constexpr Value<std::int32_t> CreateHingeConstraint =
		Value<std::int32_t>("IPhysicsEnvironment::CreateHingeConstraint slot").With(Windows64, 0x80).With(LinuxDev64, 0x88);
	inline constexpr Value<std::int32_t> CreateFixedConstraint =
		Value<std::int32_t>("IPhysicsEnvironment::CreateFixedConstraint slot").With(Windows64, 0x88).With(LinuxDev64, 0x90);
	inline constexpr Value<std::int32_t> CreateSlidingConstraint =
		Value<std::int32_t>("IPhysicsEnvironment::CreateSlidingConstraint slot").With(Windows64, 0x90).With(LinuxDev64, 0x98);
	inline constexpr Value<std::int32_t> CreateBallsocketConstraint =
		Value<std::int32_t>("IPhysicsEnvironment::CreateBallsocketConstraint slot").With(Windows64, 0x98).With(LinuxDev64, 0xA0);
	inline constexpr Value<std::int32_t> CreatePulleyConstraint =
		Value<std::int32_t>("IPhysicsEnvironment::CreatePulleyConstraint slot").With(Windows64, 0xA0).With(LinuxDev64, 0xA8);
	inline constexpr Value<std::int32_t> CreateLengthConstraint =
		Value<std::int32_t>("IPhysicsEnvironment::CreateLengthConstraint slot").With(Windows64, 0xA8).With(LinuxDev64, 0xB0);
}
