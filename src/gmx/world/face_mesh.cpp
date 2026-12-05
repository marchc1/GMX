#include "gmx/world/face_mesh.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <string>

namespace gmx::world
{
	namespace
	{
		/// Under the 16-bit index limit
		constexpr std::size_t BatchVertices = 60000;
		constexpr std::size_t MinPageSide = 4;

		math::Vector3f Narrow(const math::Vector3d& v)
		{
			return {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
		}
	}

	BspInsertMesh FaceMesh(std::span<const BrushFace> faces, const math::Vector3d& origin,
		const SkyLight* sky, const TriangleMesh* triangles, TextureOrigins* textureOrigins)
	{
		BspInsertMesh mesh;
		mesh.faces = faces.size();
		auto texels = faces.size() + (triangles ? triangles->triangles.size() : 0);
		if (texels == 0)
			return mesh;

		// square, and no smaller than the material system's smallest
		LightmapPage page;
		auto side = std::bit_ceil(static_cast<std::size_t>(std::ceil(std::sqrt(static_cast<double>(texels)))));
		page.width = page.height = static_cast<int>(std::max<std::size_t>(side, MinPageSide));
		page.texels.assign(static_cast<std::size_t>(page.width) * page.height, {});

		std::map<std::string, std::vector<std::size_t>> open;
		auto batchFor = [&](const std::string& material, std::size_t vertices) -> BspInsertBatch& {
			auto& list = open[material];
			if (list.empty() || mesh.batches[list.back()].vertices.size() + vertices > BatchVertices)
			{
				list.push_back(mesh.batches.size());
				auto& batch = mesh.batches.emplace_back();
				batch.material = material;
				batch.page = 0;
				constexpr double Unset = 1e300;
				batch.bounds = {{Unset, Unset, Unset}, {-Unset, -Unset, -Unset}};
			}
			return mesh.batches[list.back()];
		};
		auto grow = [&](BspInsertBatch& batch, const math::Vector3d& point) {
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				batch.bounds.min[axis] = std::min(batch.bounds.min[axis], point[axis] - origin[axis]);
				batch.bounds.max[axis] = std::max(batch.bounds.max[axis], point[axis] - origin[axis]);
			}
		};
		for (std::size_t f = 0; f < faces.size(); ++f)
		{
			const auto& face = faces[f];
			auto light = sky ? OpenGroundLight(*sky, face.normal) : math::Vector3d{1.0, 1.0, 1.0};
			auto column = static_cast<int>(f % static_cast<std::size_t>(page.width));
			auto row = static_cast<int>(f / static_cast<std::size_t>(page.width));
			page.texels[static_cast<std::size_t>(row * page.width + column)] = Narrow(light);

			auto& batch = batchFor(face.side->material, face.points.size());

			const auto& u = face.side->u;
			const auto& v = face.side->v;
			const auto& first = face.points.front();
			double uShift = std::floor(u.At(first) / TextureOrigins::Period) * TextureOrigins::Period;
			double vShift = std::floor(v.At(first) / TextureOrigins::Period) * TextureOrigins::Period;
			auto normal = Narrow(face.normal);
			auto tangentS = Narrow(math::Normalized(u.axis - face.normal * math::Dot(u.axis, face.normal)));
			auto tangentT = Narrow(math::Normalized(math::Cross(face.normal, math::Vector3d(tangentS))));
			float lightmap[2] = {(static_cast<float>(column) + 0.5f) / static_cast<float>(page.width),
				(static_cast<float>(row) + 0.5f) / static_cast<float>(page.height)};

			auto start = static_cast<std::uint16_t>(batch.vertices.size());
			for (const auto& point : face.points)
			{
				BspInsertVertex vertex;
				vertex.position = Narrow(point - origin);
				vertex.normal = normal;
				vertex.tangentS = tangentS;
				vertex.tangentT = tangentT;
				vertex.base[0] = static_cast<float>(u.At(point) - uShift);
				vertex.base[1] = static_cast<float>(v.At(point) - vShift);
				vertex.lightmap[0] = lightmap[0];
				vertex.lightmap[1] = lightmap[1];
				batch.vertices.push_back(vertex);
				grow(batch, point);
			}
			for (std::size_t i = 1; i + 1 < face.points.size(); ++i)
			{
				batch.indices.push_back(start);
				batch.indices.push_back(static_cast<std::uint16_t>(start + i));
				batch.indices.push_back(static_cast<std::uint16_t>(start + i + 1));
			}
		}

		for (std::size_t t = 0; triangles && t < triangles->triangles.size(); ++t)
		{
			const auto& triangle = triangles->triangles[t];
			auto normal = TriangleNormal(*triangles, triangle);
			auto light = math::Vector3d{1.0, 1.0, 1.0};
			if (sky)
			{
				// the sun as far as the ground around lets it through
				double reach = 0.0;
				for (auto corner : triangle.vertices)
					reach += triangles->vertices[corner].sun / 3.0;
				double facing = std::max(0.0, -math::Dot(normal, sky->direction));
				light = (sky->sun * (facing * reach) + sky->ambient) * (1.0 / 255.0);
			}
			auto texel = faces.size() + t;
			auto column = static_cast<int>(texel % static_cast<std::size_t>(page.width));
			auto row = static_cast<int>(texel / static_cast<std::size_t>(page.width));
			page.texels[static_cast<std::size_t>(row * page.width + column)] = Narrow(light);
			auto& batch = batchFor(triangles->materials[triangle.material], 3);
			auto start = static_cast<std::uint16_t>(batch.vertices.size());
			for (auto corner : triangle.vertices)
			{
				const auto& source = triangles->vertices[corner];
				BspInsertVertex vertex;
				vertex.position = Narrow(source.position - origin);
				vertex.normal = Narrow(normal);
				auto across = std::abs(normal.z) < 0.9 ? math::Vector3d{0.0, 0.0, 1.0} : math::Vector3d{1.0, 0.0, 0.0};
				auto tangentS = math::Normalized(math::Cross(normal, across));
				vertex.tangentS = Narrow(tangentS);
				vertex.tangentT = Narrow(math::Normalized(math::Cross(normal, tangentS)));
				std::array<double, 2> drawnFrom{};
				if (textureOrigins)
					drawnFrom = textureOrigins->Of(triangles->materials[triangle.material], source.texture);
				vertex.base[0] = static_cast<float>(source.texture[0] - drawnFrom[0]);
				vertex.base[1] = static_cast<float>(source.texture[1] - drawnFrom[1]);
				vertex.lightmap[0] = (static_cast<float>(column) + 0.5f) / static_cast<float>(page.width);
				vertex.lightmap[1] = (static_cast<float>(row) + 0.5f) / static_cast<float>(page.height);
				vertex.specular = BlendSpecular(source.blend);
				batch.vertices.push_back(vertex);
				grow(batch, source.position);
			}
			for (std::uint16_t k = 0; k < 3; ++k)
				batch.indices.push_back(static_cast<std::uint16_t>(start + k));
		}
		mesh.pages.push_back(std::move(page));
		return mesh;
	}
}
