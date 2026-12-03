#pragma once

#include "gmx/world/generator.h"
#include "gmx/world/ground.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>

namespace gmx::world
{
	/// A triangle mesh over a square grid of heights, as the ground generators make it: grid points spacing apart at full
	/// detail, twice as far apart at each detail step up. A grid cell goes in the chunk its lowest corner is in. Cells
	/// under other layers' clear stamps are left out, and flatten stamps set the heights in them. A cell whose corners are all
	/// Ground below lowHeight takes low instead of material, when there's a low: triangles across it are cut along it.
	/// blendAt gives the grid points' four-way blend weights, when there is one
	void GridGround(const ChunkRequest& request, std::span<const Stamp> stamps, double spacing, const std::string& material,
		const TextureAxis& u, const TextureAxis& v, const std::function<double(double x, double y)>& heightAt, ChunkContent& content,
		const std::string& low = {}, double lowHeight = 0.0,
		const std::function<std::array<std::uint8_t, 4>(double x, double y)>& blendAt = {});

	/// The height of GridGround's mesh at a point, without stamps: its grid points spacing apart at full detail
	double GridSurfaceAt(double x, double y, double spacing, int detail, const std::function<double(double x, double y)>& heightAt);
}
