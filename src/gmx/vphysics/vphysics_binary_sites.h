#pragma once

#include "gmx/patching/site.h"

#include <cstdint>

// vphysics.dll's sites for the double interface's view of it (vphysics_binary.h)

namespace gmx::vphysics::sites
{
	/// CPhysicsObject::GetPosition, up to the matrix call
	inline constexpr Site GetPosition = Site("CPhysicsObject::GetPosition")
		.WithSignature(Windows64,
			"48 89 5C 24 08 57 48 81 EC A0 00 00 00 48 8B 49 {ivpObject:u8} 48 8B FA 48 8D 54 24 20 49 8B D8 "
			"E8 {objectMatrix:rel32} 48 85 FF")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 55 41 54 4C 8D AD 60 FF FF FF 49 89 D4 53 48 89 F3 4C 89 EE 48 81 EC 88 00 00 00 48 8B 7F {ivpObject:u8} "
			"E8 {objectMatrix:rel32} 48 85 DB");

	/// Its angles branch: if (angles) MatrixToAngles(&matrix, angles)
	inline constexpr Site GetPositionAngles = Site("GetPosition angles")
		.WithSignature(Windows64, "48 85 DB 74 ?? 48 8B D3 48 8D 4C 24 20 E8 {matrixToAngles:rel32}")
		.WithSignature(LinuxDev64, "4D 85 E4 74 ?? 4C 89 E6 4C 89 EF E8 {matrixToAngles:rel32}");

	/// CPhysicsObject::SetPosition, up to the UpdateShadow call
	inline constexpr Site SetPosition = Site("CPhysicsObject::SetPosition")
		.WithSignature(Windows64,
			"48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 57 48 83 EC 70 48 83 79 {shadowController:u8} 00 41 0F B6 E9 49 8B F0 "
			"48 8B FA 48 8B D9 74 ?? 48 8B 01 0F 57 C0 45 33 C9 F3 0F 11 44 24 20 FF 90 {updateShadow:i32} F3 0F 10 15")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 56 49 89 D6 41 55 49 89 F5 41 54 49 89 FC 53 89 CB 48 83 EC 40 48 83 7F {shadowController:u8} 00 74 ?? "
			"48 8B 07 31 C9 66 0F EF C0 FF 90 {updateShadow:i32} 48 8D 05");

	/// Its tail: quaternion, the collisions check, EnableCollisions(false), beam
	inline constexpr Site SetPositionBeam = Site("SetPosition beam")
		.WithSignature(Windows64,
			"E8 {anglesToQuaternion:rel32} 48 8B 4B {ivpObject:u8} F7 41 {ivpFlags:u8} 00 01 00 00 74 ?? 40 84 ED 74 ?? "
			"48 8B 03 33 D2 48 8B CB FF 50 {enableCollisions:u8} 48 8B 4B ?? 4C 8D 44 24 30 45 33 C9 48 8D 54 24 50 E8 {beam:rel32}")
		// GCC tests the flag as a byte (bit 0 of +0x79 is bit 8 of +0x78), and calls EnableCollisions directly when the
		// vtable holds vphysics' own
		.WithSignature(LinuxDev64,
			"E8 {anglesToQuaternion:rel32} 49 8B 7C 24 {ivpObject:u8} F6 47 {ivpFlags:u8} 01 74 ?? 84 DB 74 ?? 49 8B 04 24 48 8D 1D ?? ?? ?? ?? "
			"48 8B 40 {enableCollisions:u8} 48 39 D8 75 ?? 4C 89 E7 E8 ?? ?? ?? ?? 49 8B 7C 24 ?? 48 8D 55 C0 31 C9 4C 89 EE E8 {beam:rel32}");

	/// The IVP_Real_Object flag that means collisions are on, as SetPositionBeam tests it: in the dword at ivpFlags on
	/// Windows (+0x78), in the byte at ivpFlags on Linux (+0x79)
	inline constexpr Value<std::uint32_t> CollisionsEnabledFlag = Value<std::uint32_t>("IVP_Real_Object collisions enabled flag")
		.With(Windows64, 0x100)
		.With(LinuxDev64, 0x1);

	// IPhysicsObject slots, MSVC order (the symbolled Linux vphysics less its second destructor); Linux has both
	inline constexpr Value<int> GetPositionSlot = Value<int>("IPhysicsObject::GetPosition slot").With(Windows64, 47).With(LinuxDev64, 48);
	inline constexpr Value<int> GetGameDataSlot = Value<int>("IPhysicsObject::GetGameData slot").With(Windows64, 17).With(LinuxDev64, 18);

	/// SetPositionMatrix: the matrix to IVP (lea rdx, [rsp+70h]; mov rcx, rdi), then its rotation to a quaternion
	inline constexpr Site SetPositionMatrixConversions = Site("SetPositionMatrix conversions")
		.WithSignature(Windows64,
			"48 8D 54 24 70 48 8B CF E8 {hlMatrixToIvp:rel32} 48 8D 54 24 70 48 8D 4C 24 50 E8 {matrixToQuaternion:rel32}")
		.WithSignature(LinuxDev64,
			"4C 89 FE 4C 89 EF E8 {hlMatrixToIvp:rel32} 4C 89 F7 4C 89 FE E8 {matrixToQuaternion:rel32}");

	/// CPhysicsObject::GetGameData: mov rax, [rcx + gameData]; ret
	inline constexpr Site GetGameData = Site("CPhysicsObject::GetGameData").WithSignature(Windows64, "48 8B 41 {gameData:u8} C3").WithSignature(LinuxDev64, "48 8B 47 {gameData:u8} C3");

	/// A constraint system's penetration push reading a pair's cores and their matrix origins
	inline constexpr Site CoreOrigins = Site("IVP_Core origins")
		.WithSignature(Windows64,
			"4C 8B BA {core:i32} 4C 8B 2C C1 48 8D 4C 24 ?? 4D 8B B5 {secondCore:i32} F2 41 0F 10 86 {origin:i32} F2 41 0F 5C 87")
		.WithSignature(LinuxDev64,
			"4D 8B AC 24 {core:i32} 4C 8B 34 D0 49 8B 96 {secondCore:i32} F2 0F 10 82 ?? ?? ?? ?? 48 89 95 ?? ?? ?? ?? "
			"F2 41 0F 5C 85 ?? ?? ?? ?? F2 0F 10 92 {origin:i32} F2 41 0F 5C 95");

	/// IVP_Cache_Object refresh adding up the core's position
	inline constexpr Site CorePositions = Site("IVP_Core position")
		.WithSignature(Windows64,
			"F2 0F 58 99 {position:i32} F2 0F 11 9B A0 00 00 00 48 8D 6B 40 F2 0F 11 93 A8 00 00 00 48 8B D5")
		.WithSignature(LinuxDev64, "66 0F 58 80 {position:i32} F2 0F 11 53 10 F2 0F 11 93 B0 00 00 00 0F 29 03 0F 29 83 A0 00 00 00");
}
