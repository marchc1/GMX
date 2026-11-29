#include "gmx/world/island_mesh.h"

#include "gmx/world/keyvalue_text.h"

#include "gmxbsplib.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cctype>
#include <cstring>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <tuple>

namespace gmx::world
{
	namespace
	{
		// stock lumps kept as bytes
		constexpr int EntitiesLump = 0;
		constexpr int TexdataLump = 2;
		constexpr int LightingLump = 8;
		constexpr int SurfedgesLump = 13;
		constexpr int VertNormalsLump = 30;
		constexpr int DispVertsLump = 33;
		constexpr int TexdataStringDataLump = 43;
		constexpr int TexdataStringTableLump = 44;
		constexpr int LightingHdrLump = 53;
		/// dtexdata_t: reflectivity, name string table index, width, height, view width, view height
		constexpr std::size_t TexdataSize = 32;
		constexpr std::size_t TexdataName = 12;
		constexpr std::size_t TexdataReflectivity = 0;
		/// CDispVert: the offset's direction, its length, and the blend alpha (0 to 255)
		constexpr std::size_t DispVertSize = 20;

		constexpr std::int32_t SurfSky2d = 0x2;
		constexpr std::int32_t SurfSky = 0x4;
		constexpr std::int32_t SurfTrigger = 0x40;
		constexpr std::int32_t SurfNoDraw = 0x80;
		constexpr std::int32_t SurfHint = 0x100;
		constexpr std::int32_t SurfSkip = 0x200;
		constexpr std::int32_t SurfNoLight = 0x400;
		constexpr std::int32_t SurfBumpLight = 0x800;
		constexpr std::int32_t NotDrawn = SurfSky2d | SurfSky | SurfTrigger | SurfNoDraw | SurfHint | SurfSkip;
		/// NUM_BUMP_VECTS + 1
		constexpr int BumpedLightmaps = 4;
		/// Under the 16-bit index limit, with room for a face
		constexpr std::size_t BatchVertices = 60000;
		constexpr int MinPageSize = 128;

		template <class T>
		T At(const gmxbsp::Bytes& bytes, std::size_t offset)
		{
			T value{};
			if (offset + sizeof(T) <= bytes.size())
				std::memcpy(&value, bytes.data() + offset, sizeof(T));
			return value;
		}

		std::string TextOf(const gmxbsp::Bytes& data)
		{
			std::string text(reinterpret_cast<const char*>(data.data()), data.size());
			if (auto end = text.find('\0'); end != std::string::npos)
				text.resize(end);
			return text;
		}

		std::string MaterialOf(const gmxbsp::Map& map, std::int32_t texdata)
		{
			const auto& data = map.stock[TexdataLump].data;
			auto nameIndex = At<std::int32_t>(data, static_cast<std::size_t>(texdata) * TexdataSize + TexdataName);
			auto offset = At<std::int32_t>(map.stock[TexdataStringTableLump].data, static_cast<std::size_t>(nameIndex) * 4);
			const auto& names = map.stock[TexdataStringDataLump].data;
			if (offset < 0 || static_cast<std::size_t>(offset) >= names.size())
				return {};
			std::string name(reinterpret_cast<const char*>(names.data()) + offset);
			std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return name;
		}

		/// The leaf a point is in, down the map's tree
		int LeafAt(const gmxbsp::Map& map, const math::Vector3d& point)
		{
			int node = map.models.empty() ? 0 : map.models[0].headnode;
			while (node >= 0 && static_cast<std::size_t>(node) < map.nodes.size())
			{
				const auto& n = map.nodes[node];
				const auto& plane = map.planes[n.planenum];
				double d = plane.normal[0] * point.x + plane.normal[1] * point.y + plane.normal[2] * point.z - plane.dist;
				node = n.children[d >= 0.0 ? 0 : 1];
			}
			return -1 - node;
		}

		/// The 3D skybox's area: where its sky_camera is
		int SkyboxArea(const gmxbsp::Map& map)
		{
			for (const auto& entity : ParseKeyValueBlocks(TextOf(map.stock[EntitiesLump].data)))
			{
				if (entity.Get("classname") != "sky_camera")
					continue;
				auto origin = NumbersIn(entity.Get("origin").value_or(""));
				if (origin.size() != 3)
					continue;
				auto leaf = LeafAt(map, {origin[0], origin[1], origin[2]});
				if (leaf >= 0 && static_cast<std::size_t>(leaf) < map.leafs.size())
					return map.leafs[leaf].area;
			}
			return -1;
		}

		math::Vector3f Narrow(const math::Vector3d& v)
		{
			return {static_cast<float>(v.x), static_cast<float>(v.y), static_cast<float>(v.z)};
		}

		/// ColorRGBExp32 to linear light
		math::Vector3f Sample(const gmxbsp::Bytes& lighting, std::size_t offset)
		{
			auto r = At<std::uint8_t>(lighting, offset);
			auto g = At<std::uint8_t>(lighting, offset + 1);
			auto b = At<std::uint8_t>(lighting, offset + 2);
			auto exponent = At<std::int8_t>(lighting, offset + 3);
			float scale = std::ldexp(1.0f, exponent) / 255.0f;
			return {r * scale, g * scale, b * scale};
		}

		/// Rows of blocks, filled top to bottom, a page at a time
		class PagePacker
		{
		public:
			PagePacker(int width, int height) : width_(width), height_(height) {}

			/// Page, x, y; nullopt when the block can't fit a page at all
			std::optional<std::tuple<int, int, int>> Place(int width, int height)
			{
				if (width > width_ || height > height_)
					return std::nullopt;
				if (pages_ == 0 || x_ + width > width_)
				{
					x_ = 0;
					y_ += row_;
					row_ = 0;
				}
				if (pages_ == 0 || y_ + height > height_)
				{
					++pages_;
					x_ = 0;
					y_ = 0;
					row_ = 0;
				}
				std::tuple<int, int, int> at{pages_ - 1, x_, y_};
				x_ += width;
				row_ = std::max(row_, height);
				return at;
			}

			int Pages() const { return pages_; }

		private:
			int width_;
			int height_;
			int pages_ = 0;
			int x_ = 0;
			int y_ = 0;
			int row_ = 0;
		};

		struct FaceInfo
		{
			std::size_t index;
			int width;
			int height;
			bool bumped;
			bool lit;
		};

		/// A face's points in its edges' order
		std::vector<math::Vector3d> FacePoints(const gmxbsp::Map& map, const gmxbsp::Face& face, const gmxbsp::Bytes& surfedges)
		{
			std::vector<math::Vector3d> points;
			for (int e = 0; e < face.numedges; ++e)
			{
				auto edge = At<std::int32_t>(surfedges, static_cast<std::size_t>(face.firstedge + e) * 4);
				const auto& record = map.edges[static_cast<std::size_t>(std::abs(edge))];
				const auto& p = map.vertexes[static_cast<std::size_t>(edge >= 0 ? record.v[0] : record.v[1])].point;
				points.push_back({p[0], p[1], p[2]});
			}
			return points;
		}

		/// A displacement's base quad as CCoreDispSurface has it: from the corner nearest its start position
		/// (FindSurfPointStartIndex, AdjustSurfPointData)
		std::array<math::Vector3d, 4> DisplacementCorners(const std::vector<math::Vector3d>& points, const gmxbsp::DispInfo& disp)
		{
			math::Vector3d start{disp.startPosition[0], disp.startPosition[1], disp.startPosition[2]};
			std::size_t first = 0;
			double nearest = 1e300;
			for (std::size_t i = 0; i < 4; ++i)
			{
				auto d = points[i] - start;
				if (auto distance = math::Dot(d, d); distance < nearest)
				{
					nearest = distance;
					first = i;
				}
			}
			return {points[first], points[(first + 1) % 4], points[(first + 2) % 4], points[(first + 3) % 4]};
		}

		/// CCoreDispInfo::CalcNormalFromEdges: the average normal of the triangles around a vertex. grid[column * size + row]
		math::Vector3d DisplacementNormal(const std::vector<math::Vector3d>& grid, int size, int row, int column)
		{
			auto at = [&](int c, int r) -> const math::Vector3d& { return grid[static_cast<std::size_t>(c * size + r)]; };
			math::Vector3d sum{};
			int count = 0;
			// the normal of from, a, b: (b - from) x (a - from)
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
	}

	std::expected<IslandMesh, std::string> BuildIslandMesh(const gmxbsp::Map& map, const IslandMeshOptions& options)
	{
		if (map.models.empty())
			return std::unexpected("the map has no world model");
		bool hdr = options.hdr && !map.facesHdr.empty() && !map.stock[LightingHdrLump].data.empty();
		const auto& faces = hdr ? map.facesHdr : map.faces;
		const auto& lighting = map.stock[hdr ? LightingHdrLump : LightingLump].data;
		const auto& surfedges = map.stock[SurfedgesLump].data;
		const auto& vertNormals = map.stock[VertNormalsLump].data;

		// each face's clusters, and whether any leaf outside the 3D skybox holds it
		auto skybox = SkyboxArea(map);
		std::vector<std::set<std::int32_t>> clusters(faces.size());
		std::vector<bool> outsideSkybox(faces.size(), false);
		for (const auto& leaf : map.leafs)
		{
			for (std::uint32_t i = 0; i < leaf.numleaffaces; ++i)
			{
				auto face = map.leafFaces[leaf.firstleafface + i];
				if (face >= faces.size())
					continue;
				if (leaf.cluster >= 0)
					clusters[face].insert(leaf.cluster);
				if (leaf.area != skybox || skybox < 0)
					outsideSkybox[face] = true;
			}
		}

		// vertex normals are handed out a face at a time, in face order, one per vertex
		std::vector<std::size_t> firstNormal(faces.size(), 0);
		for (std::size_t i = 0, next = 0; i < faces.size(); ++i)
		{
			firstNormal[i] = next;
			next += static_cast<std::size_t>(std::max(faces[i].numedges, 0));
		}

		const auto& world = map.models[0];
		std::vector<FaceInfo> drawn;
		for (auto i = static_cast<std::size_t>(world.firstface); i < static_cast<std::size_t>(world.firstface + world.numfaces) && i < faces.size(); ++i)
		{
			const auto& face = faces[i];
			if (face.texinfo < 0 || static_cast<std::size_t>(face.texinfo) >= map.texinfo.size() || face.numedges < 3)
				continue;
			if (face.dispinfo >= 0)
			{
				if (static_cast<std::size_t>(face.dispinfo) >= map.dispInfo.size() || face.numedges != 4)
					continue;
				// leaves don't list displacements: the leaf at its middle
				math::Vector3d middle{};
				for (const auto& point : FacePoints(map, face, surfedges))
					middle += point * 0.25;
				auto leaf = LeafAt(map, middle);
				if (leaf >= 0 && static_cast<std::size_t>(leaf) < map.leafs.size())
				{
					if (map.leafs[leaf].cluster >= 0)
						clusters[i].insert(map.leafs[leaf].cluster);
					outsideSkybox[i] = map.leafs[leaf].area != skybox || skybox < 0;
				}
			}
			const auto& info = map.texinfo[face.texinfo];
			if ((info.flags & NotDrawn) || !outsideSkybox[i])
				continue;
			bool lit = !(info.flags & SurfNoLight) && face.lightofs >= 0 && face.styles[0] != 255;
			bool bumped = lit && (info.flags & SurfBumpLight);
			int width = (face.lightmapSize[0] + 1) * (bumped ? BumpedLightmaps : 1);
			drawn.push_back({i, width, face.lightmapSize[1] + 1, bumped, lit});
		}

		// tallest first packs rows tighter
		std::vector<FaceInfo> order = drawn;
		std::ranges::stable_sort(order, [](const FaceInfo& a, const FaceInfo& b) {
			return a.height != b.height ? a.height > b.height : a.width > b.width;
		});
		auto pack = [&](int width, int height, std::map<std::size_t, std::tuple<int, int, int>>& placed) -> std::expected<int, std::string> {
			PagePacker packer(width, height);
			placed.clear();
			for (const auto& face : order)
			{
				if (!face.lit)
					continue;
				auto at = packer.Place(face.width, face.height);
				if (!at)
					return std::unexpected(std::format("face {}'s lightmap ({}x{}) doesn't fit a {}x{} page", face.index, face.width,
						face.height, width, height));
				placed.emplace(face.index, *at);
			}
			return packer.Pages();
		};
		// the smallest page that holds them all, wider before taller; past the largest, as many of those as it takes
		int pageWidth = MinPageSize;
		int pageHeight = MinPageSize;
		std::map<std::size_t, std::tuple<int, int, int>> placed;
		auto pages = pack(pageWidth, pageHeight, placed);
		while ((!pages || *pages > 1) && (pageWidth < options.maxPageSize || pageHeight < options.maxPageSize))
		{
			if (pageWidth <= pageHeight && pageWidth < options.maxPageSize)
				pageWidth *= 2;
			else
				pageHeight *= 2;
			pages = pack(pageWidth, pageHeight, placed);
		}
		if (!pages)
			return std::unexpected(pages.error());

		IslandMesh mesh;
		mesh.pages.resize(static_cast<std::size_t>(*pages));
		for (auto& page : mesh.pages)
		{
			page.width = pageWidth;
			page.height = pageHeight;
			page.texels.assign(static_cast<std::size_t>(pageWidth) * pageHeight, {});
		}

		// batches by material, page, and the face's first cluster
		std::map<std::tuple<std::string, int, std::int32_t>, std::vector<std::size_t>> open;
		auto batchFor = [&](const std::string& material, const math::Vector3f& reflectivity, int page, bool bumped,
							std::int32_t cluster) -> IslandBatch& {
			auto& list = open[{material, page, cluster}];
			if (list.empty() || mesh.batches[list.back()].vertices.size() > BatchVertices)
			{
				list.push_back(mesh.batches.size());
				auto& batch = mesh.batches.emplace_back();
				batch.material = material;
				batch.page = page;
				batch.bumped = bumped;
				batch.reflectivity = reflectivity;
				constexpr double Unset = 1e300;
				batch.bounds = {{Unset, Unset, Unset}, {-Unset, -Unset, -Unset}};
			}
			return mesh.batches[list.back()];
		};

		for (const auto& info : drawn)
		{
			const auto& face = faces[info.index];
			const auto& texinfo = map.texinfo[face.texinfo];
			auto material = MaterialOf(map, texinfo.texdata);
			int page = -1;
			int offsetX = 0;
			int offsetY = 0;
			if (auto found = placed.find(info.index); found != placed.end())
				std::tie(page, offsetX, offsetY) = found->second;

			// its lightmaps, style 0: one, or four side by side when bumped
			if (page >= 0)
			{
				auto& texels = mesh.pages[static_cast<std::size_t>(page)].texels;
				int w = face.lightmapSize[0] + 1;
				int h = face.lightmapSize[1] + 1;
				int maps = info.bumped ? BumpedLightmaps : 1;
				for (int m = 0; m < maps; ++m)
					for (int y = 0; y < h; ++y)
						for (int x = 0; x < w; ++x)
						{
							auto sample = static_cast<std::size_t>(face.lightofs) + 4 * static_cast<std::size_t>((m * h + y) * w + x);
							texels[static_cast<std::size_t>(offsetY + y) * pageWidth + offsetX + m * w + x] = Sample(lighting, sample);
						}
			}

			auto first = clusters[info.index].empty() || !options.splitClusters ? -1 : *clusters[info.index].begin();
			const auto& texdata = map.stock[TexdataLump].data;
			auto at = static_cast<std::size_t>(texinfo.texdata) * TexdataSize + TexdataReflectivity;
			math::Vector3f reflectivity{At<float>(texdata, at), At<float>(texdata, at + 4), At<float>(texdata, at + 8)};
			auto& batch = batchFor(material, reflectivity, page, info.bumped, first);
			for (auto cluster : clusters[info.index])
			{
				if (!std::ranges::binary_search(batch.clusters, cluster))
					batch.clusters.insert(std::ranges::upper_bound(batch.clusters, cluster), cluster);
			}

			const auto& plane = map.planes[face.planenum];
			math::Vector3f planeNormal{static_cast<float>(plane.normal[0]), static_cast<float>(plane.normal[1]), static_cast<float>(plane.normal[2])};
			if (face.side)
				planeNormal = {-planeNormal.x, -planeNormal.y, -planeNormal.z};
			// TangentSpaceSurfaceSetup: the texture's axes, and whether it's mapped backwards
			auto sAxis = math::Normalized({texinfo.textureVecs[0][0], texinfo.textureVecs[0][1], texinfo.textureVecs[0][2]});
			auto tAxis = math::Normalized({texinfo.textureVecs[1][0], texinfo.textureVecs[1][1], texinfo.textureVecs[1][2]});
			bool backwards = math::Dot(math::Vector3d(planeNormal), math::Cross(sAxis, tAxis)) > 0.0;
			auto start = static_cast<std::uint16_t>(batch.vertices.size());
			auto basis = [&](IslandVertex& vertex) {
				// TangentSpaceComputeBasis
				math::Vector3d normal(vertex.normal);
				auto tangentS = math::Normalized(math::Cross(normal, tAxis));
				auto tangentT = math::Normalized(math::Cross(tangentS, normal));
				vertex.tangentS = Narrow(backwards ? -tangentS : tangentS);
				vertex.tangentT = Narrow(tangentT);
			};
			auto grow = [&](const math::Vector3d& p) {
				for (std::size_t axis = 0; axis < 3; ++axis)
				{
					batch.bounds.min[axis] = std::min(batch.bounds.min[axis], p[axis]);
					batch.bounds.max[axis] = std::max(batch.bounds.max[axis], p[axis]);
				}
			};

			if (face.dispinfo >= 0)
			{
				// CCoreDispInfo: a grid over the base quad, each vertex pushed out by its offset. The texture coordinates
				// are the flat grid's and the lightmap stretches over the whole grid (CalcLuxelCoords, CalcDispSurfCoords)
				const auto& disp = map.dispInfo[static_cast<std::size_t>(face.dispinfo)];
				const auto& verts = map.stock[DispVertsLump].data;
				int size = (1 << std::clamp(disp.power, 0, 4)) + 1;
				auto firstVert = static_cast<std::size_t>(std::max(disp.dispVertStart, 0));
				if ((firstVert + static_cast<std::size_t>(size * size)) * DispVertSize > verts.size())
					continue;
				auto corners = DisplacementCorners(FacePoints(map, face, surfedges), disp);
				double step = 1.0 / (size - 1);
				std::vector<math::Vector3d> flat(static_cast<std::size_t>(size * size));
				std::vector<math::Vector3d> grid(flat.size());
				for (int i = 0; i < size; ++i)
				{
					auto left = corners[0] + (corners[1] - corners[0]) * (i * step);
					auto right = corners[3] + (corners[2] - corners[3]) * (i * step);
					for (int j = 0; j < size; ++j)
					{
						auto n = static_cast<std::size_t>(i * size + j);
						auto offset = (firstVert + n) * DispVertSize;
						math::Vector3d direction{At<float>(verts, offset), At<float>(verts, offset + 4), At<float>(verts, offset + 8)};
						flat[n] = left + (right - left) * (j * step);
						grid[n] = flat[n] + direction * At<float>(verts, offset + 12);
					}
				}
				for (int i = 0; i < size; ++i)
				{
					for (int j = 0; j < size; ++j)
					{
						auto n = static_cast<std::size_t>(i * size + j);
						IslandVertex vertex;
						vertex.position = Narrow(grid[n]);
						vertex.normal = Narrow(math::Normalized(DisplacementNormal(grid, size, j, i)));
						basis(vertex);
						for (int axis = 0; axis < 2; ++axis)
						{
							const auto* t = texinfo.textureVecs[axis];
							vertex.base[axis] = static_cast<float>(flat[n].x * t[0] + flat[n].y * t[1] + flat[n].z * t[2] + t[3]);
						}
						if (page >= 0)
						{
							double luxel[2] = {0.5 + face.lightmapSize[0] * j * step, 0.5 + face.lightmapSize[1] * i * step};
							vertex.lightmap[0] = static_cast<float>((offsetX + luxel[0]) / pageWidth);
							vertex.lightmap[1] = static_cast<float>((offsetY + luxel[1]) / pageHeight);
							vertex.bumpOffset = static_cast<float>(face.lightmapSize[0] + 1) / static_cast<float>(pageWidth);
						}
						else
						{
							vertex.lightmap[0] = 0.5f;
							vertex.lightmap[1] = 0.5f;
						}
						auto alpha = std::clamp(std::lround(At<float>(verts, (firstVert + n) * DispVertSize + 16)), 0l, 255l);
						vertex.color = (static_cast<std::uint32_t>(alpha) << 24) | 0xffffffu;
						grow(grid[n]);
						batch.vertices.push_back(vertex);
					}
				}
				// GenerateCollisionSurface's triangles: the diagonal flips with the index's parity
				for (int i = 0; i < size - 1; ++i)
				{
					for (int j = 0; j < size - 1; ++j)
					{
						int n = i * size + j;
						auto quad = n % 2 == 1 ? std::array<int, 6>{n, n + size, n + 1, n + 1, n + size, n + size + 1}
											   : std::array<int, 6>{n, n + size, n + size + 1, n, n + size + 1, n + 1};
						for (auto index : quad)
							batch.indices.push_back(static_cast<std::uint16_t>(start + index));
					}
				}
				++mesh.faces;
				continue;
			}

			for (int e = 0; e < face.numedges; ++e)
			{
				auto edge = At<std::int32_t>(surfedges, static_cast<std::size_t>(face.firstedge + e) * 4);
				const auto& edgeRecord = map.edges[static_cast<std::size_t>(std::abs(edge))];
				const auto& p = map.vertexes[static_cast<std::size_t>(edge >= 0 ? edgeRecord.v[0] : edgeRecord.v[1])].point;

				IslandVertex vertex;
				vertex.position = {static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2])};
				vertex.normal = planeNormal;
				auto normalIndex = firstNormal[info.index] + static_cast<std::size_t>(e);
				if (normalIndex < map.vertNormalIndices.size())
				{
					auto n = map.vertNormalIndices[normalIndex];
					if ((n + 1) * 12 <= vertNormals.size())
						vertex.normal = {At<float>(vertNormals, n * 12), At<float>(vertNormals, n * 12 + 4), At<float>(vertNormals, n * 12 + 8)};
				}
				basis(vertex);
				for (int axis = 0; axis < 2; ++axis)
				{
					const auto* t = texinfo.textureVecs[axis];
					vertex.base[axis] = static_cast<float>(p[0] * t[0] + p[1] * t[1] + p[2] * t[2] + t[3]);
				}
				if (page >= 0)
				{
					// SurfComputeLightmapCoordinate: the luxel, then its offset into the page
					for (int axis = 0; axis < 2; ++axis)
					{
						const auto* l = texinfo.lightmapVecs[axis];
						double luxel = p[0] * l[0] + p[1] * l[1] + p[2] * l[2] + l[3] - static_cast<double>(face.lightmapMins[axis]) + 0.5;
						vertex.lightmap[axis] = static_cast<float>(((axis == 0 ? offsetX : offsetY) + luxel) / (axis == 0 ? pageWidth : pageHeight));
					}
					vertex.bumpOffset = static_cast<float>(face.lightmapSize[0] + 1) / static_cast<float>(pageWidth);
				}
				else
				{
					vertex.lightmap[0] = 0.5f;
					vertex.lightmap[1] = 0.5f;
				}
				grow({p[0], p[1], p[2]});
				batch.vertices.push_back(vertex);
			}
			// a convex polygon: a fan
			for (int e = 2; e < face.numedges; ++e)
			{
				batch.indices.push_back(start);
				batch.indices.push_back(static_cast<std::uint16_t>(start + e - 1));
				batch.indices.push_back(static_cast<std::uint16_t>(start + e));
			}
			++mesh.faces;
		}
		return mesh;
	}

	IslandMesh FarMeshOf(const IslandMesh& mesh, const std::vector<bool>& drawn, const std::string& material)
	{
		IslandMesh far;
		far.faces = mesh.faces;
		auto gamma = [](float linear) {
			auto value = std::pow(std::clamp(linear, 0.0f, 1.0f), 1.0f / 2.2f) * 255.0f;
			return static_cast<std::uint32_t>(std::clamp(std::lround(value), 0l, 255l));
		};
		auto lightAt = [&](const IslandBatch& batch, const IslandVertex& vertex) -> math::Vector3f {
			if (batch.page < 0 || static_cast<std::size_t>(batch.page) >= mesh.pages.size())
				return {1.0f, 1.0f, 1.0f};
			const auto& page = mesh.pages[static_cast<std::size_t>(batch.page)];
			auto x = std::clamp(static_cast<int>(vertex.lightmap[0] * static_cast<float>(page.width)), 0, page.width - 1);
			auto y = std::clamp(static_cast<int>(vertex.lightmap[1] * static_cast<float>(page.height)), 0, page.height - 1);
			return page.texels[static_cast<std::size_t>(y) * static_cast<std::size_t>(page.width) + static_cast<std::size_t>(x)];
		};

		for (std::size_t b = 0; b < mesh.batches.size(); ++b)
		{
			if (b >= drawn.size() || !drawn[b])
				continue;
			const auto& batch = mesh.batches[b];
			if (far.batches.empty() || far.batches.back().vertices.size() + batch.vertices.size() > BatchVertices)
			{
				auto& next = far.batches.emplace_back();
				next.material = material;
				constexpr double Unset = 1e300;
				next.bounds = {{Unset, Unset, Unset}, {-Unset, -Unset, -Unset}};
			}
			auto& out = far.batches.back();
			auto start = static_cast<std::uint16_t>(out.vertices.size());
			for (const auto& vertex : batch.vertices)
			{
				auto light = lightAt(batch, vertex);
				auto colour = vertex;
				colour.color = 0xff000000u | (gamma(batch.reflectivity.x * light.x) << 16) | (gamma(batch.reflectivity.y * light.y) << 8) |
					gamma(batch.reflectivity.z * light.z);
				out.vertices.push_back(colour);
			}
			for (auto index : batch.indices)
				out.indices.push_back(static_cast<std::uint16_t>(start + index));
			for (std::size_t axis = 0; axis < 3; ++axis)
			{
				out.bounds.min[axis] = std::min(out.bounds.min[axis], batch.bounds.min[axis]);
				out.bounds.max[axis] = std::max(out.bounds.max[axis], batch.bounds.max[axis]);
			}
		}
		return far;
	}
}
