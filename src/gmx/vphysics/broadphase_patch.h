#pragma once

#include "gmx/math/vector.h"
#include "gmx/patching/patch.h"

#include <cstdint>
#include <optional>

// IVP's broadphase (the OV tree) keeps every object's bounding sphere centre as float metres, and works out its grid
// cell with floorf/ceilf: 8 m steps at 2^32 in. Two bodies a few metres apart can round to different floats and never
// become a pair, so they go through each other.
// Far out, a sphere's centre is kept in double on the side, and its cell and its overlap tests use that. Near the
// origin the tree runs as stock

namespace gmx::vphysics
{
	struct BroadphaseSites
	{
		/// IVP_OV_Tree_Manager::insert_ov_element
		std::uintptr_t insert = 0;
		/// IVP_OV_Tree_Manager::calc_optimal_box
		std::uintptr_t optimalBox = 0;
		/// collect_collision_partners and collect_subbox_collision_partners
		std::uintptr_t collect = 0;
		std::uintptr_t collectSubbox = 0;
		/// IVP_U_Vector::increment_mem, for the partners found
		std::uintptr_t growVector = 0;
		/// ~IVP_OV_Element
		std::uintptr_t elementDestructor = 0;

		static std::expected<BroadphaseSites, std::string> Locate(const ModuleImage& image);
	};

	/// The cell calc_optimal_box picks: grid coordinates of its corner, then rasterlevel and sizelevel
	struct BroadphaseCell
	{
		int x = 0;
		int y = 0;
		int z = 0;
		int rasterLevel = 0;
		int sizeLevel = 0;
	};

	/// calc_optimal_box with a double centre. Its coordinates stay well inside int: past that, cells get bigger.
	/// Returns the radius it used
	double OptimalCell(const math::Vector3d& center, double minRadius, double maxRadius, BroadphaseCell& cell);

	class BroadphasePatch final : public Patch
	{
	public:
		std::string_view Name() const override { return "vphysics far broadphase"; }
		std::string_view Module() const override { return "vphysics.dll"; }
		std::expected<void, std::string> Apply(const ModuleImage& image) override;
	};
}
