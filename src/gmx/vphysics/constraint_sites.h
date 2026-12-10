#pragma once

#include "gmx/patching/site.h"

#include <cstddef>
#include <string_view>

// vphysics.dll's sites for the far constraints' creation (constraint_patch.h)

namespace gmx::vphysics::sites
{
	/// Every creator: allocate the constraint, attach both objects, then the type's setup (2026.09.17: sub_18000CEA0
	/// ballsocket .. sub_18000D600 sliding). It matches every creator, which a Site can't stand for: each type's is the
	/// one of them that calls its setup
	inline constexpr Value<std::string_view> ConstraintCreatorPattern = Value<std::string_view>("constraint creator pattern")
		.With(Windows64,
			"48 89 5C 24 10 48 89 6C 24 18 57 41 56 41 57 48 83 EC 20 4C 8B F9 4D 8B F1 B9 ?? 00 00 00 49 8B E8 48 8B FA E8")
		// Linux: Create*Constraint(IVP_Environment*, CPhysicsObject*, CPhysicsObject*, IPhysicsConstraintGroup*, const params&)
		.With(LinuxDev64,
			"55 48 89 E5 41 57 4D 89 C7 41 56 49 89 CE 41 55 49 89 FD BF ?? 00 00 00 41 54 53 48 89 F3 48 83 EC 18 48 89 55 C8 E8");
	/// How far into a creator its setup call is looked for. GCC's creators are 0x70 apart, the setup called at +0x49
	inline constexpr Value<std::size_t> ConstraintCreatorReach =
		Value<std::size_t>("constraint creator reach").With(Windows64, 0x100).With(LinuxDev64, 0x60);

	// Each type's setup, which its creator calls (Linux: CPhysicsConstraint::Init*, through the constraint type it passes on)
	inline constexpr Site BallsocketSetup = Site("ballsocket constraint setup")
		.WithSignature(Windows64, "48 8B C4 53 55 48 81 EC 88 00 00 00 F3 0F 10 1D ?? ?? ?? ?? 0F 57 C0 F3")
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 41 56 41 55 41 54 49 89 FC 53 48 89 CB 48 83 EC 78 48 89 B5 78 FF FF FF 48 89 D6 BA 04 00 00 00");
	inline constexpr Site FixedSetup = Site("fixed constraint setup")
		.WithSignature(Windows64, "48 89 5C 24 08 48 89 6C 24 10 48 89 74 24 18 48 89 7C 24 20 41 54 41 56 41 57 48 81 EC A0 00 00")
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 41 56 4C 8D B5 00 FF FF FF 41 55 4C 8D BD 50 FF FF FF 49 89 D5 BA 03 00 00 00");
	inline constexpr Site HingeSetup = Site("hinge constraint setup")
		.WithSignature(Windows64, "48 8B C4 48 89 58 08 48 89 70 10 48 89 78 18 55 41 54 41 55 41 56 41 57 48 8D 68 98 48 81 EC 40")
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 49 89 D7 BA 02 00 00 00 41 56 4C 8D B5 40 FF FF FF");
	inline constexpr Site LengthSetup = Site("length constraint setup")
		.WithSignature(Windows64, "48 8B C4 53 57 48 81 EC 88 00 00 00 F3 0F 10 1D ?? ?? ?? ?? 0F 57 C0 F3")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 49 89 FC 53 48 89 CB 48 81 EC 88 00 00 00 48 89 B5 68 FF FF FF 48 89 D6 BA 07 00 00 00");
	inline constexpr Site RagdollSetup = Site("ragdoll constraint setup")
		.WithSignature(Windows64, "40 55 56 41 54 41 55 41 56 48 8D AC 24 70 FE FF FF 48 81 EC 90 02 00 00")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 4C 8D B1 80 00 00 00 41 55 4C 89 F0 45 31 ED 41 54 49 89 FC 53 48 89 CB 31 C9 48 81 EC 38 02 00 00");
	inline constexpr Site SlidingSetup = Site("sliding constraint setup")
		.WithSignature(Windows64, "48 8B C4 48 89 58 08 48 89 70 10 48 89 78 18 55 41 54 41 55 41 56 41 57 48 8D 68 C8 48 81 EC 10")
		.WithSignature(LinuxDev64, "55 48 89 E5 41 57 41 56 4C 8D BD 50 FF FF FF 41 55 49 89 D5 BA 05 00 00 00");
	inline constexpr Site PulleySetup = Site("pulley constraint setup")
		.WithSignature(Windows64, "48 8B C4 55 53 57 48 8D 68 A1 48 81 EC B0 00 00 00 F3 0F 10 1D ?? ?? ?? ?? 0F 57 C0 F3 0F 10 15")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 49 89 FC 53 48 89 CB 48 81 EC A8 00 00 00 48 89 B5 48 FF FF FF 48 89 D6 BA 06 00 00 00");

	/// sub_1800216D0(world, start, end, springparams_t*)
	inline constexpr Site SpringCreator = Site("spring creator")
		.WithSignature(Windows64,
			"48 89 5C 24 08 48 89 74 24 10 48 89 7C 24 18 55 41 56 41 57 48 8D 6C 24 B9 48 81 EC 00 01 00 00 48 8B F1 49 8B D9")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 4C 8D BD 70 FF FF FF 41 56 41 55 49 89 CD 41 54 49 89 F4 53 48 89 D3 48 81 EC 08 01 00 00");
	/// sub_18003B9A0(template, index, const float* local): anchors[index + 1] = local
	inline constexpr Site HingeAnchor = Site("hinge anchor")
		.WithSignature(Windows64,
			"41 8B 00 4C 63 CA 49 FF C1 49 C1 E1 05 41 89 04 09 41 8B 40 04 41 89 44 09 04 41 8B 40 08 41 89 44 09 08 C3")
		// Linux: hk_Hinge_BP_Builder::set_position_os(int, const hk_Vector3&)
		.WithSignature(LinuxDev64,
			"48 63 F6 F3 0F 10 02 48 C1 E6 05 48 01 F7 F3 0F 11 47 20 F3 0F 10 42 04 F3 0F 11 47 24 F3 0F 10 42 08 F3 0F 11 47 28 C3");

	/// sub_18003BB30(pulley, blueprint): a flat copy, pulley points to +0x50 and +0x60
	inline constexpr Site PulleyInit = Site("pulley init")
		.WithSignature(Windows64,
			"8B 42 04 89 41 70 8B 42 08 89 41 74 8B 02 89 41 78 8B 42 0C 89 41 7C 8B 42 10 89 41 30 8B 42 14 89 41 34 "
			"8B 42 18 89 41 38 8B 42 20 89 41 40 8B 42 24 89 41 44 8B 42 28 89 41 48 8B 42 30 89 41 50 8B 42 34 89 41 54 "
			"8B 42 38 89 41 58 8B 42 40 89 41 60 8B 42 44 89 41 64 8B 42 48 89 41 68 0F B6 42 50 88 81 80 00 00 00 C3")
		// GCC inlines the init into both hk_Pulley_Constraint constructors: on Linux this is the one taking an hk_Environment,
		// and PulleyInitInSystem the other
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 54 49 89 D4 48 89 CA 53 4C 89 C1 41 B8 95 01 00 00 48 89 FB E8 ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? "
			"66 0F EF C0 0F 11 43 20 48 89 03 49 8B 44 24 10");

	/// Linux only: hk_Pulley_Constraint(hk_Local_Constraint_System*, const hk_Pulley_BP*, hk_Rigid_Body*, hk_Rigid_Body*)
	inline constexpr Site PulleyInitInSystem = Site("pulley init in a constraint system")
		.WithSignature(LinuxDev64,
			"55 41 B9 10 01 00 00 48 89 E5 41 54 49 89 D4 48 89 CA 53 4C 89 C1 41 B8 95 01 00 00 48 89 FB E8 ?? ?? ?? ?? "
			"48 8D 05 ?? ?? ?? ?? F3 41 0F 7E 04 24");

	/// CPhysicsConstraint::m_HkConstraint
	inline constexpr Value<std::ptrdiff_t> HavanaConstraint =
		Value<std::ptrdiff_t>("CPhysicsConstraint::m_HkConstraint").With(Windows64, 0x20).With(LinuxDev64, 0x20);
}
