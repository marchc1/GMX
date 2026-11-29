#include "gmx/world/displacement_grid.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace gmx::world
{
	namespace
	{
		constexpr int SurfedgesLump = 13;
		constexpr int DispVertsLump = 33;
		/// CDispVert: the offset's direction, its length, and the blend alpha
		constexpr std::size_t DispVertSize = 20;
		constexpr std::int32_t FlagsInMinTess = static_cast<std::int32_t>(0x80000000u);

		template <class T>
		T At(const gmxbsp::Bytes& bytes, std::size_t offset)
		{
			T value{};
			if (offset + sizeof(T) <= bytes.size())
				std::memcpy(&value, bytes.data() + offset, sizeof(T));
			return value;
		}
	}

	std::vector<math::Vector3d> FacePoints(const gmxbsp::Map& map, const gmxbsp::Face& face)
	{
		const auto& surfedges = map.stock[SurfedgesLump].data;
		std::vector<math::Vector3d> points;
		for (int e = 0; e < face.numedges; ++e)
		{
			auto edge = At<std::int32_t>(surfedges, static_cast<std::size_t>(face.firstedge + e) * 4);
			auto index = static_cast<std::size_t>(std::abs(edge));
			if (index >= map.edges.size())
				return {};
			auto vertex = static_cast<std::size_t>(edge >= 0 ? map.edges[index].v[0] : map.edges[index].v[1]);
			if (vertex >= map.vertexes.size())
				return {};
			const auto& p = map.vertexes[vertex].point;
			points.push_back({p[0], p[1], p[2]});
		}
		return points;
	}

	std::optional<DisplacementGrid> DisplacementOf(const gmxbsp::Map& map, const gmxbsp::Face& face)
	{
		if (face.dispinfo < 0 || static_cast<std::size_t>(face.dispinfo) >= map.dispInfo.size() || face.numedges != 4)
			return std::nullopt;
		const auto& disp = map.dispInfo[static_cast<std::size_t>(face.dispinfo)];
		if (disp.power < 1 || disp.power > 4 || disp.dispVertStart < 0)
			return std::nullopt;
		auto points = FacePoints(map, face);
		if (points.size() != 4)
			return std::nullopt;
		DisplacementGrid grid;
		grid.size = (1 << disp.power) + 1;
		auto count = static_cast<std::size_t>(grid.size * grid.size);
		const auto& verts = map.stock[DispVertsLump].data;
		auto first = static_cast<std::size_t>(disp.dispVertStart);
		if ((first + count) * DispVertSize > verts.size())
			return std::nullopt;
		if (disp.minTess & FlagsInMinTess)
			grid.flags = disp.minTess & ~FlagsInMinTess;

		// FindSurfPointStartIndex, AdjustSurfPointData
		math::Vector3d start{disp.startPosition[0], disp.startPosition[1], disp.startPosition[2]};
		std::size_t nearest = 0;
		double best = 1e300;
		for (std::size_t i = 0; i < 4; ++i)
		{
			auto d = points[i] - start;
			if (auto distance = math::Dot(d, d); distance < best)
			{
				best = distance;
				nearest = i;
			}
		}
		std::array<math::Vector3d, 4> corners;
		for (std::size_t i = 0; i < 4; ++i)
			corners[i] = points[(nearest + i) % 4];

		// GenerateDispSurf
		grid.flat.resize(count);
		grid.positions.resize(count);
		grid.alphas.resize(count);
		double step = 1.0 / (grid.size - 1);
		for (int i = 0; i < grid.size; ++i)
		{
			auto left = corners[0] + (corners[1] - corners[0]) * (i * step);
			auto right = corners[3] + (corners[2] - corners[3]) * (i * step);
			for (int j = 0; j < grid.size; ++j)
			{
				auto n = static_cast<std::size_t>(i * grid.size + j);
				auto offset = (first + n) * DispVertSize;
				math::Vector3d direction{At<float>(verts, offset), At<float>(verts, offset + 4), At<float>(verts, offset + 8)};
				grid.flat[n] = left + (right - left) * (j * step);
				grid.positions[n] = grid.flat[n] + direction * At<float>(verts, offset + 12);
				grid.alphas[n] = At<float>(verts, offset + 16);
			}
		}
		return grid;
	}

	math::Vector3d DisplacementNormal(const DisplacementGrid& grid, int i, int j)
	{
		// builddisp.cpp names j the row and i the column
		int size = grid.size;
		int row = j;
		int column = i;
		auto at = [&](int c, int r) -> const math::Vector3d& { return grid.positions[static_cast<std::size_t>(c * size + r)]; };
		math::Vector3d sum{};
		int count = 0;
		// (b - from) x (a - from)
		auto add = [&](const math::Vector3d& from, const math::Vector3d& a, const math::Vector3d& b) {
			sum += math::Normalized(math::Cross(b - from, a - from));
			++count;
		};
		bool left = row > 0;
		bool right = row < size - 1;
		bool down = column > 0;
		bool up = column < size - 1;
		if (right && up)
		{
			add(at(column, row), at(column + 1, row), at(column, row + 1));
			add(at(column, row + 1), at(column + 1, row), at(column + 1, row + 1));
		}
		if (left && up)
		{
			add(at(column, row - 1), at(column + 1, row - 1), at(column, row));
			add(at(column, row), at(column + 1, row - 1), at(column + 1, row));
		}
		if (left && down)
		{
			add(at(column - 1, row - 1), at(column, row - 1), at(column - 1, row));
			add(at(column - 1, row), at(column, row - 1), at(column, row));
		}
		if (right && down)
		{
			add(at(column - 1, row), at(column, row), at(column - 1, row + 1));
			add(at(column - 1, row + 1), at(column, row), at(column, row + 1));
		}
		return count > 0 ? sum * (1.0 / count) : math::Vector3d{0.0, 0.0, 1.0};
	}

	std::vector<int> DisplacementTriangles(int size)
	{
		std::vector<int> indices;
		indices.reserve(static_cast<std::size_t>((size - 1) * (size - 1) * 6));
		for (int i = 0; i < size - 1; ++i)
		{
			for (int j = 0; j < size - 1; ++j)
			{
				int n = i * size + j;
				// BuildTriTLtoBR, BuildTriBLtoTR
				auto quad = n % 2 == 1 ? std::array<int, 6>{n, n + size, n + 1, n + 1, n + size, n + size + 1}
									   : std::array<int, 6>{n, n + size, n + size + 1, n, n + size + 1, n + 1};
				indices.insert(indices.end(), quad.begin(), quad.end());
			}
		}
		return indices;
	}
}
