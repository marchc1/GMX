#pragma once

#include "gmx/patching/site.h"

#include <cstddef>

// vphysics.dll's sites for the far broadphase patch (broadphase_patch.h)

namespace gmx::vphysics::sites
{
	/// sub_18009ECB0 in 2026.09.17: if (!element) return 0, then calc_optimal_box
	inline constexpr Site InsertOvElement = Site("IVP_OV_Tree_Manager::insert_ov_element")
		.WithSignature(Windows64,
			"40 56 41 57 48 83 EC 38 4C 8B FA 48 8B F1 48 85 D2 75 0B 0F 57 C0 48 83 C4 38 41 5F 5E C3 48 89 5C 24 50 "
			"48 89 7C 24 60 4C 89 74 24 30 0F 29 74 24 20 E8 {optimalBox:rel32}")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 41 54 53 48 83 EC 28 48 85 F6 0F 84 ?? ?? ?? ?? 49 89 F5 48 89 D3 49 89 FC "
			"E8 {optimalBox:rel32}");
	/// ...and at its end, with the partners vector set: collect_collision_partners(this, element, root, node)
	inline constexpr Site InsertCollect = Site("insert_ov_element's partners")
		.WithSignature(Windows64, "48 89 46 40 48 85 C0 74 ?? 4D 8B 06 4C 8B CF 49 8B D7 48 8B CE E8 {collect:rel32}")
		.WithSignature(LinuxDev64, "48 85 DB 49 89 5C 24 40 74 ?? 49 8B 54 24 58 4C 89 F1 4C 89 EE 4C 89 E7 E8 {collect:rel32}");

	/// sub_18009E3D0: each element of the node against ours, as float centres (+0x20) and radii (+0x30)
	inline constexpr Site CollectPartners = Site("collect_collision_partners")
		.WithSignature(Windows64,
			"48 89 5C 24 10 48 89 6C 24 18 56 57 41 54 41 56 41 57 48 83 EC 20 41 0F B7 70 32 49 8B D9 48 83 EE 01 "
			"49 8B E8 4C 8B F2 4C 8B F9 0F 88 ?? ?? ?? ?? 48 8B 45 38 4C 8B 24 F0 F3 41 0F 10 44 24 20")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 49 89 D6 41 55 49 89 F5 41 54 49 89 FC 53 48 89 CB 48 83 EC 28 0F B7 42 32 85 C0 0F 84");
	/// ...the partner added: if (n >= size) increment_mem
	inline constexpr Site CollectGrow = Site("the partners' increment_mem")
		.WithSignature(Windows64, "49 8B 7F 40 0F B7 07 66 39 47 02 72 08 48 8B CF E8 {grow:rel32}")
		.WithSignature(LinuxDev64,
			"49 8B 54 24 40 0F B7 72 02 66 3B 32 0F 82 ?? ?? ?? ?? 48 89 D7 48 89 45 B8 48 89 4D C0 48 89 55 C8 E8 {grow:rel32}");

	/// sub_18009E630
	inline constexpr Site CollectSubboxPartners = Site("collect_subbox_collision_partners")
		.WithSignature(Windows64,
			"48 89 5C 24 18 55 56 41 56 48 83 EC 20 48 89 7C 24 40 49 8B E8 41 0F B7 78 32 48 8B F2 48 83 EF 01 "
			"4C 8B F1 0F 88 ?? ?? ?? ?? 4C 89 7C 24 48")
		.WithSignature(LinuxDev64,
			"55 48 89 E5 41 57 41 56 41 55 49 89 F5 41 54 53 48 89 D3 48 83 EC 18 0F B7 72 32 48 89 7D C8 85 F6 0F 84");
	/// sub_18009DAE0: the vtable put back, then the hull manager let go
	inline constexpr Site OvElementDestructor = Site("~IVP_OV_Element")
		.WithSignature(Windows64,
			"48 89 6C 24 20 56 48 83 EC 20 48 8D 05 ?? ?? ?? ?? 48 89 5C 24 30 48 89 01 48 8B F1 48 8B 49 18 33 ED")
		// Linux: the complete object destructor, which the deleting one calls
		.WithSignature(LinuxDev64,
			"55 48 8D 05 ?? ?? ?? ?? 48 89 E5 53 48 89 FB 48 83 EC 08 48 89 07 48 8B 7F 18 48 85 FF 74 ?? 8B 73 08 48 83 C7 20 E8");

	// IVP_OV_Element
	inline constexpr Value<std::ptrdiff_t> OvElementCenter = Value<std::ptrdiff_t>("IVP_OV_Element::center").With(Windows64, 0x20).With(LinuxDev64, 0x20);
	inline constexpr Value<std::ptrdiff_t> OvElementRadius = Value<std::ptrdiff_t>("IVP_OV_Element::radius").With(Windows64, 0x30).With(LinuxDev64, 0x30);
	inline constexpr Value<std::ptrdiff_t> OvElementObject =
		Value<std::ptrdiff_t>("IVP_OV_Element::real_object").With(Windows64, 0x38).With(LinuxDev64, 0x38);
	// IVP_OV_Node: its cell, then its child nodes and its elements as IVP_U_Vectors
	inline constexpr Value<std::ptrdiff_t> OvNodeRasterLevel = Value<std::ptrdiff_t>("IVP_OV_Node rasterlevel").With(Windows64, 0x0C).With(LinuxDev64, 0x0C);
	inline constexpr Value<std::ptrdiff_t> OvNodeSizeLevel = Value<std::ptrdiff_t>("IVP_OV_Node sizelevel").With(Windows64, 0x10).With(LinuxDev64, 0x10);
	inline constexpr Value<std::ptrdiff_t> OvNodeChildren = Value<std::ptrdiff_t>("IVP_OV_Node::children").With(Windows64, 0x20).With(LinuxDev64, 0x20);
	inline constexpr Value<std::ptrdiff_t> OvNodeElements = Value<std::ptrdiff_t>("IVP_OV_Node::elements").With(Windows64, 0x30).With(LinuxDev64, 0x30);
	/// IVP_OV_Tree_Manager::collision_partners
	inline constexpr Value<std::ptrdiff_t> OvManagerPartners =
		Value<std::ptrdiff_t>("IVP_OV_Tree_Manager::collision_partners").With(Windows64, 0x40).With(LinuxDev64, 0x40);
}
