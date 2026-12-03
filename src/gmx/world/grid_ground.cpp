#include "gmx/world/grid_ground.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <utility>
#include <vector>

namespace gmx::world
{
	double GridSurfaceAt(double x, double y, double fullSpacing, int detail, const std::function<double(double x, double y)>& heightAt)
	{
		double spacing = std::ldexp(fullSpacing, detail);
		double x0 = std::floor(x / spacing) * spacing, y0 = std::floor(y / spacing) * spacing;
		double fx = (x - x0) / spacing, fy = (y - y0) / spacing;
		double a = heightAt(x0, y0), c = heightAt(x0 + spacing, y0 + spacing);
		// the cell's two triangles meet on the diagonal from its lowest corner
		if (fx >= fy)
		{
			double b = heightAt(x0 + spacing, y0);
			return a + (b - a) * fx + (c - b) * fy;
		}
		double d = heightAt(x0, y0 + spacing);
		return a + (d - a) * fy + (c - d) * fx;
	}

	void GridGround(const ChunkRequest& request, std::span<const Stamp> stamps, double fullSpacing, const std::string& materialName,
		const TextureAxis& u, const TextureAxis& v, const std::function<double(double x, double y)>& heightAt, ChunkContent& content,
		const std::string& low, double lowHeight, const std::function<std::array<std::uint8_t, 4>(double x, double y)>& blendAt)
	{
		const auto& bounds = request.bounds;
		double spacing = std::ldexp(fullSpacing, request.detail);
		auto first = [&](double at) { return static_cast<std::int64_t>(std::ceil(at / spacing)); };
		auto firstX = first(bounds.min.x);
		auto firstY = first(bounds.min.y);
		// grid points from the first inside to the first past the far side, for the cells that start inside
		auto columns = static_cast<std::size_t>(std::max<std::int64_t>(first(bounds.max.x) - firstX + 1, 0));
		auto rows = static_cast<std::size_t>(std::max<std::int64_t>(first(bounds.max.y) - firstY + 1, 0));
		if (columns < 2 || rows < 2)
			return;

		std::vector<double> heights(columns * rows);
		for (std::size_t j = 0; j < rows; ++j)
		{
			for (std::size_t i = 0; i < columns; ++i)
			{
				double x = static_cast<double>(firstX + static_cast<std::int64_t>(i)) * spacing;
				double y = static_cast<double>(firstY + static_cast<std::int64_t>(j)) * spacing;
				double height = heightAt(x, y);
				for (const auto& stamp : stamps)
				{
					if (stamp.kind == Stamp::Kind::Flatten && x >= stamp.region.min.x && x <= stamp.region.max.x && y >= stamp.region.min.y &&
						y <= stamp.region.max.y)
					{
						height = stamp.height;
						break;
					}
				}
				heights[j * columns + i] = height;
			}
		}

		auto& mesh = content.mesh;
		auto material = mesh.Material(materialName);
		auto lowMaterial = low.empty() ? material : mesh.Material(low);
		std::vector<std::uint32_t> made(columns * rows, ~0u);
		auto vertex = [&](std::size_t i, std::size_t j) {
			auto index = j * columns + i;
			if (made[index] != ~0u)
				return made[index];
			math::Vector3d position{static_cast<double>(firstX + static_cast<std::int64_t>(i)) * spacing,
				static_cast<double>(firstY + static_cast<std::int64_t>(j)) * spacing, heights[index]};
			MeshVertex out;
			out.position = position;
			out.texture[0] = u.At(position);
			out.texture[1] = v.At(position);
			if (blendAt)
				out.blend = blendAt(position.x, position.y);
			made[index] = static_cast<std::uint32_t>(mesh.vertices.size());
			mesh.vertices.push_back(out);
			return made[index];
		};

		// where an edge crosses lowHeight, the same from both its triangles
		std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> cuts;
		auto cut = [&](std::uint32_t a, std::uint32_t b) {
			auto key = std::minmax(a, b);
			if (auto found = cuts.find(key); found != cuts.end())
				return found->second;
			const auto* from = &mesh.vertices[a];
			const auto* to = &mesh.vertices[b];
			// from the same end whichever triangle asks, so neighbouring chunks get the same point
			if (std::tie(to->position.x, to->position.y) < std::tie(from->position.x, from->position.y))
				std::swap(from, to);
			double t = (lowHeight - from->position.z) / (to->position.z - from->position.z);
			MeshVertex out;
			out.position = from->position + (to->position - from->position) * t;
			for (std::size_t k = 0; k < 4; ++k)
				out.blend[k] = static_cast<std::uint8_t>(std::lround(from->blend[k] + (to->blend[k] - from->blend[k]) * t));
			out.position.z = lowHeight;
			out.texture[0] = u.At(out.position);
			out.texture[1] = v.At(out.position);
			auto index = static_cast<std::uint32_t>(mesh.vertices.size());
			mesh.vertices.push_back(out);
			cuts.emplace(key, index);
			return index;
		};
		auto add = [&](std::array<std::uint32_t, 3> triangle) {
			std::array<bool, 3> below{};
			int count = 0;
			for (std::size_t k = 0; k < 3; ++k)
			{
				below[k] = mesh.vertices[triangle[k]].position.z < lowHeight;
				count += below[k];
			}
			if (lowMaterial == material || count == 0 || count == 3)
			{
				mesh.triangles.push_back({triangle, count == 3 ? lowMaterial : material});
				return;
			}
			// the corner on its own side, then the other two in winding order
			std::size_t k = 0;
			while (below[k] == below[(k + 1) % 3] || below[k] == below[(k + 2) % 3])
				++k;
			auto p = triangle[k], q = triangle[(k + 1) % 3], r = triangle[(k + 2) % 3];
			auto pq = cut(p, q), pr = cut(p, r);
			auto alone = below[k] ? lowMaterial : material, rest = below[k] ? material : lowMaterial;
			// a corner right on lowHeight leaves one with no area
			for (auto [piece, drawn] : {std::pair{std::array{p, pq, pr}, alone}, std::pair{std::array{pq, q, r}, rest}, std::pair{std::array{pq, r, pr}, rest}})
			{
				const auto& x = mesh.vertices[piece[0]].position;
				const auto& y = mesh.vertices[piece[1]].position;
				const auto& z = mesh.vertices[piece[2]].position;
				if (x != y && y != z && z != x)
					mesh.triangles.push_back({piece, drawn});
			}
		};

		for (std::size_t j = 0; j + 1 < rows; ++j)
		{
			for (std::size_t i = 0; i + 1 < columns; ++i)
			{
				double x = static_cast<double>(firstX + static_cast<std::int64_t>(i)) * spacing;
				double y = static_cast<double>(firstY + static_cast<std::int64_t>(j)) * spacing;
				if (x >= bounds.max.x || y >= bounds.max.y)
					continue;
				double corners[4] = {heights[j * columns + i], heights[j * columns + i + 1], heights[(j + 1) * columns + i + 1],
					heights[(j + 1) * columns + i]};
				double lowest = *std::min_element(std::begin(corners), std::end(corners));
				if (lowest < bounds.min.z || lowest >= bounds.max.z)
					continue;
				math::Vector3d middle{x + spacing * 0.5, y + spacing * 0.5, (corners[0] + corners[1] + corners[2] + corners[3]) * 0.25};
				bool cleared = std::ranges::any_of(stamps, [&](const Stamp& stamp) {
					return stamp.kind == Stamp::Kind::Clear && middle.x >= stamp.region.min.x && middle.x <= stamp.region.max.x &&
						middle.y >= stamp.region.min.y && middle.y <= stamp.region.max.y && middle.z >= stamp.region.min.z &&
						middle.z <= stamp.region.max.z;
				});
				if (cleared)
					continue;
				auto a = vertex(i, j);
				auto b = vertex(i + 1, j);
				auto c = vertex(i + 1, j + 1);
				auto d = vertex(i, j + 1);
				// clockwise seen from above
				add({a, c, b});
				add({a, d, c});
			}
		}
	}
}
