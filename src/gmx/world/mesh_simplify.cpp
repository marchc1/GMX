#include "gmx/world/mesh_simplify.h"

#include <meshoptimizer.h>

#include <cmath>
#include <map>
#include <tuple>

namespace gmx::world
{
	namespace
	{
		/// Texture coordinates are the same to a 64th of a texel
		constexpr double TexelSteps = 64.0;
		/// How near a grid line a vertex is on it
		constexpr double OnGrid = 1e-3;

		bool OnGridLine(double value, double grid)
		{
			if (grid <= 0.0)
				return false;
			double cells = value / grid;
			return std::abs(cells - std::round(cells)) * grid < OnGrid;
		}
	}

	Simplified Simplify(const TriangleMesh& mesh, double error, double grid)
	{
		Simplified out;
		out.mesh.materials = mesh.materials;
		auto bounds = BoundsOf(mesh);
		if (mesh.triangles.empty() || !bounds)
			return out;
		auto middle = (bounds->min + bounds->max) * 0.5;

		// one vertex per place, texture coordinates and material. Where they differ is a seam meshoptimizer keeps closed, and
		// collapses don't cross, so a texture only slides along itself, as far as the surface moves
		using Key = std::tuple<double, double, double, double, double, std::uint32_t, std::uint32_t>;
		std::map<Key, std::uint32_t> welded;
		std::vector<std::uint32_t> source;
		std::vector<std::uint32_t> material;
		std::vector<unsigned int> indices;
		indices.reserve(mesh.triangles.size() * 3);
		for (const auto& triangle : mesh.triangles)
		{
			for (auto v : triangle.vertices)
			{
				const auto& vertex = mesh.vertices[v];
				std::uint32_t blend = 0;
				for (auto weight : vertex.blend)
					blend = (blend << 8) | weight;
				Key key{vertex.position.x, vertex.position.y, vertex.position.z, std::round(vertex.texture[0] * TexelSteps), std::round(vertex.texture[1] * TexelSteps),
					triangle.material, blend};
				auto [at, made] = welded.try_emplace(key, static_cast<std::uint32_t>(source.size()));
				if (made)
				{
					source.push_back(v);
					material.push_back(triangle.material);
				}
				indices.push_back(at->second);
			}
		}

		std::vector<float> positions(source.size() * 3);
		std::vector<unsigned char> locked(source.size());
		for (std::size_t i = 0; i < source.size(); ++i)
		{
			const auto& vertex = mesh.vertices[source[i]];
			auto local = vertex.position - middle;
			positions[i * 3] = static_cast<float>(local.x);
			positions[i * 3 + 1] = static_cast<float>(local.y);
			positions[i * 3 + 2] = static_cast<float>(local.z);
			locked[i] = OnGridLine(vertex.position.x, grid) || OnGridLine(vertex.position.y, grid);
		}
		std::vector<unsigned int> kept(indices.size());
		float reached = 0.0f;
		kept.resize(meshopt_simplifyWithAttributes(kept.data(), indices.data(), indices.size(), positions.data(), source.size(), sizeof(float) * 3,
			nullptr, 0, nullptr, 0, locked.data(), 0, static_cast<float>(error), meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPrune, &reached));
		out.error = reached;

		std::vector<std::uint32_t> placed(source.size(), UINT32_MAX);
		for (std::size_t i = 0; i + 2 < kept.size(); i += 3)
		{
			MeshTriangle triangle;
			for (int k = 0; k < 3; ++k)
			{
				auto v = kept[i + k];
				if (placed[v] == UINT32_MAX)
				{
					placed[v] = static_cast<std::uint32_t>(out.mesh.vertices.size());
					out.mesh.vertices.push_back(mesh.vertices[source[v]]);
					out.sources.push_back(source[v]);
				}
				triangle.vertices[k] = placed[v];
			}
			triangle.material = material[kept[i]];
			out.mesh.triangles.push_back(triangle);
		}
		return out;
	}
}
