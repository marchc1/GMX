#include "gmx/vphysics/broadphase_patch.h"

#include <gtest/gtest.h>

#include <bit>
#include <cmath>
#include <cstdint>

using gmx::math::Vector3d;
using gmx::vphysics::BroadphaseCell;
using gmx::vphysics::OptimalCell;

namespace
{
	/// sub_18009DF30 as shipped, with min == max: float centre, floorf and ceilf
	BroadphaseCell StockCell(const Vector3d& center, double radius)
	{
		float c[3] = {static_cast<float>(center.x), static_cast<float>(center.y), static_cast<float>(center.z)};
		int level = static_cast<int>((std::bit_cast<std::uint64_t>(radius + radius) >> 52) & 0x7FF) - 1022;
		if (level < -40)
			level = -40;
		BroadphaseCell cell;
		int* low[3] = {&cell.x, &cell.y, &cell.z};
		for (;; ++level)
		{
			double inverse = std::ldexp(1.0, -(level - 1));
			bool fits = true;
			for (int k = 0; k < 3 && fits; ++k)
			{
				*low[k] = static_cast<int>(std::floor(static_cast<float>((c[k] - radius) * inverse)));
				fits = static_cast<int>(std::ceil(static_cast<float>((c[k] + radius) * inverse))) <= *low[k] + 2;
			}
			if (fits)
				break;
		}
		cell.rasterLevel = level - 1;
		cell.sizeLevel = level;
		return cell;
	}

	bool Contains(const BroadphaseCell& cell, const Vector3d& center, double radius)
	{
		double raster = std::ldexp(1.0, cell.rasterLevel);
		double c[3] = {center.x, center.y, center.z};
		int low[3] = {cell.x, cell.y, cell.z};
		for (int k = 0; k < 3; ++k)
		{
			if (low[k] * raster > c[k] - radius || (low[k] + 2) * raster < c[k] + radius)
				return false;
		}
		return true;
	}
}

TEST(Broadphase, PicksStocksCellNearTheOrigin)
{
	for (const auto& [center, radius] : {std::pair{Vector3d{1.25, -3.5, 7.0}, 0.6}, std::pair{Vector3d{-120.3, 40.0, 0.01}, 2.5},
			 std::pair{Vector3d{300.0, 300.0, -300.0}, 0.05}})
	{
		BroadphaseCell cell;
		EXPECT_EQ(OptimalCell(center, radius, radius, cell), radius);
		auto stock = StockCell(center, radius);
		EXPECT_EQ(cell.x, stock.x);
		EXPECT_EQ(cell.y, stock.y);
		EXPECT_EQ(cell.z, stock.z);
		EXPECT_EQ(cell.rasterLevel, stock.rasterLevel);
		EXPECT_EQ(cell.sizeLevel, stock.sizeLevel);
	}
}

TEST(Broadphase, FarCellsHoldTheirSphere)
{
	// 2^32 + 777 in: floats are 8 m apart here
	Vector3d center{109092189.0538, -2.31, 0.4};
	BroadphaseCell cell;
	OptimalCell(center, 0.75, 0.75, cell);
	EXPECT_TRUE(Contains(cell, center, 0.75));
}

TEST(Broadphase, CellsStayInsideInt)
{
	// 2^40 in, past where a small sphere's grid coordinate fits in an int
	Vector3d center{2.0 * 1.4e10, 1.4e10, -1.4e10};
	BroadphaseCell cell;
	OptimalCell(center, 0.1, 0.1, cell);
	EXPECT_TRUE(Contains(cell, center, 0.1));
	EXPECT_LT(std::abs(static_cast<double>(cell.x)), 1073741825.0);
}
