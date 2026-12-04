#include "gmx/world/triangle_mesh.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <map>
#include <unordered_map>

namespace gmx::world
{
	namespace
	{
		constexpr std::size_t HeaderSize = 16;
		constexpr std::size_t VertexSize = 44;
		constexpr std::size_t TriangleSize = 16;

		template <class T>
		void Put(std::vector<std::uint8_t>& bytes, const T& value)
		{
			auto at = bytes.size();
			bytes.resize(at + sizeof(T));
			std::memcpy(bytes.data() + at, &value, sizeof(T));
		}

		template <class T>
		T Take(std::span<const std::uint8_t> bytes, std::size_t at)
		{
			T value;
			std::memcpy(&value, bytes.data() + at, sizeof(T));
			return value;
		}

		math::Vector3d AreaNormal(const TriangleMesh& mesh, const MeshTriangle& triangle)
		{
			const auto& a = mesh.vertices[triangle.vertices[0]].position;
			const auto& b = mesh.vertices[triangle.vertices[1]].position;
			const auto& c = mesh.vertices[triangle.vertices[2]].position;
			// clockwise from the front
			return math::Cross(c - a, b - a);
		}
	}

	std::uint32_t TriangleMesh::Material(std::string_view name)
	{
		if (auto found = std::ranges::find(materials, name); found != materials.end())
			return static_cast<std::uint32_t>(found - materials.begin());
		materials.emplace_back(name);
		return static_cast<std::uint32_t>(materials.size() - 1);
	}

	void Append(TriangleMesh& to, const TriangleMesh& from, const math::Vector3d& offset)
	{
		auto first = static_cast<std::uint32_t>(to.vertices.size());
		for (auto vertex : from.vertices)
		{
			vertex.position += offset;
			to.vertices.push_back(vertex);
		}
		std::vector<std::uint32_t> materials;
		for (const auto& name : from.materials)
			materials.push_back(to.Material(name));
		for (auto triangle : from.triangles)
		{
			for (auto& vertex : triangle.vertices)
				vertex += first;
			triangle.material = triangle.material < materials.size() ? materials[triangle.material] : 0;
			to.triangles.push_back(triangle);
		}
	}

	std::optional<partition::Bounds> BoundsOf(const TriangleMesh& mesh)
	{
		if (mesh.vertices.empty())
			return std::nullopt;
		partition::Bounds bounds{mesh.vertices.front().position, mesh.vertices.front().position};
		for (const auto& vertex : mesh.vertices)
		{
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				bounds.min[axis] = std::min(bounds.min[axis], vertex.position[axis]);
				bounds.max[axis] = std::max(bounds.max[axis], vertex.position[axis]);
			}
		}
		return bounds;
	}

	math::Vector3d TriangleNormal(const TriangleMesh& mesh, const MeshTriangle& triangle)
	{
		auto normal = AreaNormal(mesh, triangle);
		auto length = math::Length(normal);
		return length > 0.0 ? normal / length : math::Vector3d{};
	}

	std::vector<math::Vector3d> VertexNormals(const TriangleMesh& mesh, const TriangleMesh* around, const math::Vector3d& aroundOrigin,
		std::pair<std::size_t, std::size_t> skip)
	{
		std::vector<math::Vector3d> normals(mesh.vertices.size());
		for (const auto& triangle : mesh.triangles)
		{
			auto normal = AreaNormal(mesh, triangle);
			for (auto vertex : triangle.vertices)
				normals[vertex] += normal;
		}
		if (around)
		{
			auto keyOf = [](const math::Vector3d& p) {
				return std::array{std::llround(p.x * 256.0), std::llround(p.y * 256.0), std::llround(p.z * 256.0)};
			};
			std::map<std::array<long long, 3>, std::uint32_t> at;
			for (std::uint32_t v = 0; v < mesh.vertices.size(); ++v)
				at.emplace(keyOf(mesh.vertices[v].position), v);
			for (std::size_t t = 0; t < around->triangles.size(); ++t)
			{
				if (t >= skip.first && t < skip.second)
					continue;
				const auto& triangle = around->triangles[t];
				auto normal = AreaNormal(*around, triangle);
				for (auto corner : triangle.vertices)
				{
					if (auto found = at.find(keyOf(around->vertices[corner].position - aroundOrigin)); found != at.end())
						normals[found->second] += normal;
				}
			}
		}
		for (auto& normal : normals)
		{
			auto length = math::Length(normal);
			normal = length > 0.0 ? normal / length : math::Vector3d{0.0, 0.0, 1.0};
		}
		return normals;
	}

	std::vector<std::pair<std::uint32_t, int>> OpenEdges(const TriangleMesh& mesh)
	{
		std::unordered_map<std::uint64_t, int> uses;
		auto key = [](std::uint32_t a, std::uint32_t b) {
			return (static_cast<std::uint64_t>(std::min(a, b)) << 32) | std::max(a, b);
		};
		for (const auto& triangle : mesh.triangles)
		{
			for (int k = 0; k < 3; ++k)
				++uses[key(triangle.vertices[static_cast<std::size_t>(k)], triangle.vertices[static_cast<std::size_t>((k + 1) % 3)])];
		}
		std::vector<std::pair<std::uint32_t, int>> open;
		for (std::uint32_t t = 0; t < mesh.triangles.size(); ++t)
		{
			const auto& corners = mesh.triangles[t].vertices;
			for (int k = 0; k < 3; ++k)
			{
				if (uses[key(corners[static_cast<std::size_t>(k)], corners[static_cast<std::size_t>((k + 1) % 3)])] == 1)
					open.emplace_back(t, k);
			}
		}
		return open;
	}

	std::vector<std::pair<std::uint32_t, int>> BorderEdges(const TriangleMesh& mesh, double grid)
	{
		auto edges = OpenEdges(mesh);
		if (!(grid > 0.0))
			return edges;
		auto onLine = [grid](double a, double b) { return a == b && std::abs(a - std::round(a / grid) * grid) < 1e-6; };
		std::erase_if(edges, [&](const std::pair<std::uint32_t, int>& edge) {
			const auto& triangle = mesh.triangles[edge.first];
			const auto& a = mesh.vertices[triangle.vertices[static_cast<std::size_t>(edge.second)]].position;
			const auto& b = mesh.vertices[triangle.vertices[static_cast<std::size_t>((edge.second + 1) % 3)]].position;
			return !onLine(a.x, b.x) && !onLine(a.y, b.y);
		});
		return edges;
	}

	TriangleMesh WithSkirts(const TriangleMesh& mesh, double depth, double grid)
	{
		auto out = mesh;
		for (auto [t, k] : BorderEdges(mesh, grid))
		{
			const auto& triangle = mesh.triangles[t];
			auto a = triangle.vertices[static_cast<std::size_t>(k)];
			auto b = triangle.vertices[static_cast<std::size_t>((k + 1) % 3)];
			auto first = static_cast<std::uint32_t>(out.vertices.size());
			for (auto corner : {a, b})
			{
				auto below = mesh.vertices[corner];
				below.position.z -= depth;
				out.vertices.push_back(below);
			}
			auto aBelow = first;
			auto bBelow = first + 1;
			for (const auto& corners : {std::array{a, b, bBelow}, std::array{a, bBelow, aBelow}, std::array{a, bBelow, b},
					 std::array{a, aBelow, bBelow}})
				out.triangles.push_back({corners, triangle.material});
		}
		return out;
	}

	std::vector<std::uint8_t> MeshLumpOf(const TriangleMesh& mesh)
	{
		std::vector<std::uint8_t> bytes;
		Put(bytes, static_cast<std::int32_t>(mesh.vertices.size()));
		Put(bytes, static_cast<std::int32_t>(mesh.triangles.size()));
		Put(bytes, static_cast<std::int32_t>(mesh.materials.size()));
		Put(bytes, std::int32_t{0});
		for (const auto& vertex : mesh.vertices)
		{
			Put(bytes, vertex.position.x);
			Put(bytes, vertex.position.y);
			Put(bytes, vertex.position.z);
			Put(bytes, vertex.texture[0]);
			Put(bytes, vertex.texture[1]);
			Put(bytes, vertex.blend);
		}
		for (const auto& triangle : mesh.triangles)
		{
			for (auto vertex : triangle.vertices)
				Put(bytes, vertex);
			Put(bytes, triangle.material);
		}
		for (const auto& name : mesh.materials)
		{
			bytes.insert(bytes.end(), name.begin(), name.end());
			bytes.push_back(0);
		}
		return bytes;
	}

	std::expected<TriangleMesh, std::string> MeshFromLump(std::span<const std::uint8_t> lump)
	{
		if (lump.size() < HeaderSize)
			return std::unexpected("the mesh lump is shorter than its header");
		auto vertexCount = Take<std::int32_t>(lump, 0);
		auto triangleCount = Take<std::int32_t>(lump, 4);
		auto materialCount = Take<std::int32_t>(lump, 8);
		if (vertexCount < 0 || triangleCount < 0 || materialCount < 0)
			return std::unexpected("the mesh lump has a negative count");
		auto names = HeaderSize + static_cast<std::size_t>(vertexCount) * VertexSize + static_cast<std::size_t>(triangleCount) * TriangleSize;
		if (lump.size() < names)
			return std::unexpected(std::format("the mesh lump is {} bytes, too short for {} vertices and {} triangles", lump.size(),
				vertexCount, triangleCount));

		TriangleMesh mesh;
		mesh.vertices.resize(static_cast<std::size_t>(vertexCount));
		for (std::size_t i = 0; i < mesh.vertices.size(); ++i)
		{
			auto at = HeaderSize + i * VertexSize;
			auto& vertex = mesh.vertices[i];
			vertex.position = {Take<double>(lump, at), Take<double>(lump, at + 8), Take<double>(lump, at + 16)};
			vertex.texture[0] = Take<double>(lump, at + 24);
			vertex.texture[1] = Take<double>(lump, at + 32);
			vertex.blend = Take<std::array<std::uint8_t, 4>>(lump, at + 40);
		}
		mesh.triangles.resize(static_cast<std::size_t>(triangleCount));
		for (std::size_t i = 0; i < mesh.triangles.size(); ++i)
		{
			auto at = HeaderSize + mesh.vertices.size() * VertexSize + i * TriangleSize;
			auto& triangle = mesh.triangles[i];
			for (std::size_t k = 0; k < 3; ++k)
			{
				triangle.vertices[k] = Take<std::uint32_t>(lump, at + k * 4);
				if (triangle.vertices[k] >= mesh.vertices.size())
					return std::unexpected(std::format("mesh triangle {} uses vertex {} of {}", i, triangle.vertices[k], mesh.vertices.size()));
			}
			triangle.material = Take<std::uint32_t>(lump, at + 12);
			if (triangle.material >= static_cast<std::uint32_t>(materialCount))
				return std::unexpected(std::format("mesh triangle {} uses material {} of {}", i, triangle.material, materialCount));
		}
		auto at = names;
		for (std::int32_t i = 0; i < materialCount; ++i)
		{
			auto end = std::find(lump.begin() + static_cast<std::ptrdiff_t>(at), lump.end(), std::uint8_t{0});
			if (end == lump.end())
				return std::unexpected(std::format("mesh material {} doesn't end", i));
			mesh.materials.emplace_back(reinterpret_cast<const char*>(lump.data() + at), static_cast<std::size_t>(end - lump.begin()) - at);
			at = static_cast<std::size_t>(end - lump.begin()) + 1;
		}
		return mesh;
	}
}
