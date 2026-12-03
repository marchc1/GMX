#include "gmx/world/grid_ground.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace gmx::world
{
	void GridGround(const ChunkRequest& request, std::span<const Stamp> stamps, double fullSpacing, const std::string& materialName,
		const TextureAxis& u, const TextureAxis& v, const std::function<double(double x, double y)>& heightAt, ChunkContent& content,
		const std::string& low, double lowHeight)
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
			made[index] = static_cast<std::uint32_t>(mesh.vertices.size());
			mesh.vertices.push_back(out);
			return made[index];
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
				double highest = *std::max_element(std::begin(corners), std::end(corners));
				auto drawn = highest < lowHeight ? lowMaterial : material;
				mesh.triangles.push_back({{a, c, b}, drawn});
				mesh.triangles.push_back({{a, d, c}, drawn});
			}
		}
	}
}
